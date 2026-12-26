import UIKit
import OpenGLES
import QuartzCore

/// Presents the newest core frame. The core renders into slot textures in the sharegroup
/// shared with this view's context (see Core/gfx_ios.m); emu_view_frame hands over the
/// texture name, and this view blits it as a letterboxed full-screen quad.
/// Framebuffer orientation: v = 1 is the top of the game screen.
final class GLView: UIView {
    override class var layerClass: AnyClass { CAEAGLLayer.self }
    private var eaglLayer: CAEAGLLayer { layer as! CAEAGLLayer }

    private var context: EAGLContext?
    private var displayLink: CADisplayLink?
    private var framebuffer: GLuint = 0
    private var renderbuffer: GLuint = 0
    private var drawableW: GLint = 0
    private var drawableH: GLint = 0
    private var program: GLuint = 0
    private var vao: GLuint = 0
    private var vbo: GLuint = 0
    private var texUniform: GLint = -1
    private var setupDone = false
    /// What was last presented, so an unchanged frame is not blitted and
    /// presented again on every display tick (the game often runs below
    /// the display rate; the layer keeps showing the last presented frame).
    private var presentedTex: GLuint = 0
    private var presentedRect = CGRect.zero
    private var presentedDrawable = CGSize.zero
    private var presentedFilter = true

    /// 0 keep aspect, 1 integer multiple, 2 stretch (Android aspect setting).
    var aspectMode = 0 { didSet { setNeedsDisplay() } }
    /// Texture filtering: true = linear (smooth), false = nearest (sharp).
    var linearFilter = true
    /// The game's screen size, for the integer-multiple mode and touch mapping.
    var gameSize = CGSize(width: 640, height: 480)
    /// Upright screens: the picture never starts above this y (the safe
    /// area). It sits upper-centre with the pad wrapping around it, as in
    /// the Android reference video.
    var pictureTop: CGFloat = 0 { didSet { setNeedsDisplay() } }
    /// Wide screens: stick the picture to the top instead of centring it
    /// (Android place 1, "위쪽에 붙이기"). Upright screens already sit at
    /// the top; stretch fills the screen either way.
    var placeTop = false { didSet { setNeedsDisplay() } }
    /// Called once when the first real frame is presented (startup hint).
    var onFirstFrame: (() -> Void)?
    private var frameShown = false
    func resetFrameShown() { frameShown = false }

    /// Where the picture sits inside this view, in points (top-left origin).
    /// Touch input maps through this rect into game coordinates.
    func pictureRect() -> CGRect {
        let vw = bounds.width, vh = bounds.height
        guard vw > 0, vh > 0, gameSize.width > 0, gameSize.height > 0 else { return bounds }
        if vh > vw {
            // Upright: full width, upper-centre, the pad wrapping around it
            // (SELECT/START and the clusters overlap its lower corners).
            // Stretch falls back to keep-aspect here, as on Android.
            // About 85% of the width, upper-centre, so the shoulder row
            // stays above it and SELECT/START sit over its lower corners.
            let aspect = gameSize.width / gameSize.height
            var dw = vw * 0.85, dh = dw / aspect
            if aspectMode == 1 {
                let k = min(Int(vw * 0.85 / gameSize.width), Int(vh / gameSize.height))
                if k >= 1 { dw = gameSize.width * CGFloat(k); dh = gameSize.height * CGFloat(k) }
            }
            if dh > vh { dh = vh; dw = vh * aspect }
            let y = max(min(pictureTop, vh / 4), (vh - dh) / 2 - vh * 0.11)
            return CGRect(x: (vw - dw) / 2, y: y, width: dw, height: dh)
        }
        // Android pictureRect: place > 0 puts the top at the cut-out
        // depth, clamped so the picture still fits.
        func topY(_ dh: CGFloat) -> CGFloat {
            placeTop ? max(0, min(pictureTop, vh - dh)) : (vh - dh) / 2
        }
        switch aspectMode {
        case 1:
            // Integer magnification only when the original frame fits;
            // below 1x it falls back to keep-aspect instead of clipping
            // (Android ScreenLayout).
            let fit = min(vw / gameSize.width, vh / gameSize.height)
            if fit >= 1 {
                let k = fit.rounded(.down)
                let dw = gameSize.width * k, dh = gameSize.height * k
                return CGRect(x: (vw - dw) / 2, y: topY(dh), width: dw, height: dh)
            }
            let aspect = gameSize.width / gameSize.height
            var dw = vw, dh = vw / aspect
            if dh > vh { dh = vh; dw = vh * aspect }
            return CGRect(x: (vw - dw) / 2, y: topY(dh), width: dw, height: dh)
        case 2:
            return bounds
        default:
            let aspect = gameSize.width / gameSize.height
            var dw = vw, dh = vw / aspect
            if dh > vh { dh = vh; dw = vh * aspect }
            return CGRect(x: (vw - dw) / 2, y: topY(dh), width: dw, height: dh)
        }
    }

    override init(frame: CGRect) {
        super.init(frame: frame)
        commonInit()
    }
    required init?(coder: NSCoder) {
        super.init(coder: coder)
        commonInit()
    }

    private func commonInit() {
        backgroundColor = .black
        isOpaque = true
        contentScaleFactor = UIScreen.main.scale
        eaglLayer.isOpaque = true
        eaglLayer.contentsScale = contentScaleFactor
        eaglLayer.drawableProperties = [
            kEAGLDrawablePropertyRetainedBacking: false,
            kEAGLDrawablePropertyColorFormat: kEAGLColorFormatRGBA8,
        ]
        // Join the core's sharegroup (created on demand by the getter), so slot
        // textures produced on the emulation thread are valid in this context.
        if let ptr = ios_gfx_sharegroup() {
            let group = Unmanaged<EAGLSharegroup>.fromOpaque(ptr).takeUnretainedValue()
            context = EAGLContext(api: .openGLES3, sharegroup: group)
        }
        if context == nil {
            NSLog("GLView: no shared-group EAGLContext, trying a private one")
            context = EAGLContext(api: .openGLES3)
            if let group = context?.sharegroup {
                ios_gfx_set_sharegroup(Unmanaged.passUnretained(group).toOpaque())
            }
        }
    }

    override func didMoveToWindow() {
        super.didMoveToWindow()
        if window != nil {
            if let scale = window?.screen.scale {
                contentScaleFactor = scale
                eaglLayer.contentsScale = scale
            }
            startDisplayLink()
        } else {
            stopDisplayLink()
        }
    }

    private func startDisplayLink() {
        guard displayLink == nil else { return }
        let link = CADisplayLink(target: self, selector: #selector(drawFrame))
        // The game's vblank is 60 Hz; asking a 120 Hz display for 60 ticks
        // halves the wakeups and blits for the same picture.
        if #available(iOS 15.0, *) {
            link.preferredFrameRateRange = CAFrameRateRange(minimum: 30, maximum: 60, preferred: 60)
        }
        link.add(to: .main, forMode: .common)
        displayLink = link
    }
    private func stopDisplayLink() {
        displayLink?.invalidate()
        displayLink = nil
    }

    // MARK: - GL setup

    private func compileShader(_ type: GLenum, _ source: String) -> GLuint {
        let shader = glCreateShader(type)
        var src: UnsafePointer<GLchar>? = (source as NSString).utf8String
        glShaderSource(shader, 1, &src, nil)
        glCompileShader(shader)
        var ok: GLint = 0
        glGetShaderiv(shader, GLenum(GL_COMPILE_STATUS), &ok)
        if ok == 0 {
            var log = [GLchar](repeating: 0, count: 512)
            glGetShaderInfoLog(shader, GLsizei(log.count), nil, &log)
            NSLog("GLView shader: %@", String(cString: log))
        }
        return shader
    }

    private func setupGL() {
        guard !setupDone, let context else { return }
        EAGLContext.setCurrent(context)
        let vs = """
        #version 300 es
        layout(location=0) in vec2 pos;
        layout(location=1) in vec2 uv;
        out vec2 vuv;
        void main() { vuv = uv; gl_Position = vec4(pos, 0.0, 1.0); }
        """
        let fs = """
        #version 300 es
        precision highp float;
        in vec2 vuv;
        out vec4 o;
        uniform sampler2D tex;
        void main() { o = texture(tex, vuv); }
        """
        program = glCreateProgram()
        glAttachShader(program, compileShader(GLenum(GL_VERTEX_SHADER), vs))
        glAttachShader(program, compileShader(GLenum(GL_FRAGMENT_SHADER), fs))
        glLinkProgram(program)
        var ok: GLint = 0
        glGetProgramiv(program, GLenum(GL_LINK_STATUS), &ok)
        if ok == 0 { NSLog("GLView: program link failed") }
        texUniform = glGetUniformLocation(program, "tex")

        // Triangle strip: pos.xy, uv. v = 1 is the top of the game screen.
        let verts: [GLfloat] = [
            -1, -1, 0, 0,
             1, -1, 1, 0,
            -1,  1, 0, 1,
             1,  1, 1, 1,
        ]
        glGenVertexArrays(1, &vao)
        glBindVertexArray(vao)
        glGenBuffers(1, &vbo)
        glBindBuffer(GLenum(GL_ARRAY_BUFFER), vbo)
        verts.withUnsafeBufferPointer { buf in
            glBufferData(GLenum(GL_ARRAY_BUFFER), GLsizeiptr(verts.count * MemoryLayout<GLfloat>.size),
                         buf.baseAddress, GLenum(GL_STATIC_DRAW))
        }
        let stride = GLsizei(4 * MemoryLayout<GLfloat>.size)
        glVertexAttribPointer(0, 2, GLenum(GL_FLOAT), GLboolean(0), stride, nil)
        glEnableVertexAttribArray(0)
        glVertexAttribPointer(1, 2, GLenum(GL_FLOAT), GLboolean(0), stride,
                              UnsafeRawPointer(bitPattern: 2 * MemoryLayout<GLfloat>.size))
        glEnableVertexAttribArray(1)

        glGenFramebuffers(1, &framebuffer)
        glGenRenderbuffers(1, &renderbuffer)
        setupDone = true
    }

    /// (Re)allocates the renderbuffer when the drawable size changed. Returns false
    /// while the view has no size yet.
    private func ensureRenderbuffer() -> Bool {
        let wantW = GLint((bounds.width * contentScaleFactor).rounded())
        let wantH = GLint((bounds.height * contentScaleFactor).rounded())
        guard wantW > 0, wantH > 0 else { return false }
        if wantW == drawableW && wantH == drawableH { return true }
        guard let context else { return false }
        glBindFramebuffer(GLenum(GL_FRAMEBUFFER), framebuffer)
        glBindRenderbuffer(GLenum(GL_RENDERBUFFER), renderbuffer)
        context.renderbufferStorage(Int(GL_RENDERBUFFER), from: eaglLayer)
        glFramebufferRenderbuffer(GLenum(GL_FRAMEBUFFER), GLenum(GL_COLOR_ATTACHMENT0),
                                  GLenum(GL_RENDERBUFFER), renderbuffer)
        var w: GLint = 0, h: GLint = 0
        glGetRenderbufferParameteriv(GLenum(GL_RENDERBUFFER), GLenum(GL_RENDERBUFFER_WIDTH), &w)
        glGetRenderbufferParameteriv(GLenum(GL_RENDERBUFFER), GLenum(GL_RENDERBUFFER_HEIGHT), &h)
        drawableW = w
        drawableH = h
        return w > 0 && h > 0
    }

    @objc private func drawFrame() {
        guard let context else { return }  // no GLES3 context: stay black, never crash
        setupGL()
        EAGLContext.setCurrent(context)
        guard ensureRenderbuffer() else { return }
        var fw: Int32 = 0, fh: Int32 = 0, isNew: Int32 = 0
        let tex = emu_view_frame(&fw, &fh, &isNew)
        let r = pictureRect()
        let drawable = CGSize(width: CGFloat(drawableW), height: CGFloat(drawableH))
        // isNew is a bitmask (1.3.28): only bit0 means a new frame.
        // Bit1 (stale dialogue generation) and bit2 (staff_roll) can be
        // set on the frame already shown and must not force a re-blit.
        if (isNew & 1) == 0 && GLuint(tex) == presentedTex && r == presentedRect &&
            drawable == presentedDrawable && linearFilter == presentedFilter {
            return   // same frame already on screen; nothing to blit or present
        }
        glBindFramebuffer(GLenum(GL_FRAMEBUFFER), framebuffer)
        glViewport(0, 0, GLsizei(drawableW), GLsizei(drawableH))
        glClearColor(0, 0, 0, 1)
        glClear(GLbitfield(GL_COLOR_BUFFER_BIT))

        if tex != 0 && fw > 0 && fh > 0 && program != 0 {
            // Viewport from pictureRect (points, top-left) into drawable pixels
            // (bottom-left origin).
            let s = contentScaleFactor
            glViewport(GLint(r.minX * s), GLint(CGFloat(drawableH) - r.maxY * s),
                       GLsizei(r.width * s), GLsizei(r.height * s))
            glUseProgram(program)
            glBindVertexArray(vao)
            glActiveTexture(GLenum(GL_TEXTURE0))
            glBindTexture(GLenum(GL_TEXTURE_2D), GLuint(tex))
            let filter: GLint = linearFilter ? GL_LINEAR : GL_NEAREST
            glTexParameteri(GLenum(GL_TEXTURE_2D), GLenum(GL_TEXTURE_MIN_FILTER), filter)
            glTexParameteri(GLenum(GL_TEXTURE_2D), GLenum(GL_TEXTURE_MAG_FILTER), filter)
            glTexParameteri(GLenum(GL_TEXTURE_2D), GLenum(GL_TEXTURE_WRAP_S), GL_CLAMP_TO_EDGE)
            glTexParameteri(GLenum(GL_TEXTURE_2D), GLenum(GL_TEXTURE_WRAP_T), GL_CLAMP_TO_EDGE)
            glUniform1i(texUniform, 0)
            glDrawArrays(GLenum(GL_TRIANGLE_STRIP), 0, 4)
        }
        glBindRenderbuffer(GLenum(GL_RENDERBUFFER), renderbuffer)
        context.presentRenderbuffer(Int(GL_RENDERBUFFER))
        if !frameShown && tex != 0 {
            frameShown = true
            onFirstFrame?()
        }
        presentedTex = GLuint(tex)
        presentedRect = r
        presentedDrawable = drawable
        presentedFilter = linearFilter
    }
}
