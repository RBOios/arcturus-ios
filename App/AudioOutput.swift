import AVFoundation

/// Pulls 44.1 kHz stereo PCM from the core (emu_audio_render) through an
/// AVAudioSourceNode. The render block runs on the audio thread; it only touches
/// the preallocated scratch buffer and the core's render entry point.
final class AudioOutput {
    private let engine = AVAudioEngine()
    private var node: AVAudioSourceNode?
    private let scratch: UnsafeMutablePointer<Int16>
    private let scratchFrames = 8192
    private var started = false

    init() {
        scratch = UnsafeMutablePointer<Int16>.allocate(capacity: scratchFrames * 2)
        scratch.initialize(repeating: 0, count: scratchFrames * 2)
    }
    deinit {
        scratch.deinitialize(count: scratchFrames * 2)
        scratch.deallocate()
    }

    func start() {
        guard !started else { return }
        started = true
        let session = AVAudioSession.sharedInstance()
        do {
            try session.setCategory(.playback, mode: .default)
            try session.setActive(true)
        } catch {
            NSLog("AudioOutput session: %@", error.localizedDescription)
        }
        guard let format = AVAudioFormat(standardFormatWithSampleRate: 44100, channels: 2) else { return }
        let scratch = self.scratch
        let scratchFrames = self.scratchFrames
        let node = AVAudioSourceNode(format: format) { isSilence, _, frameCount, audioBufferList -> OSStatus in
            let abl = UnsafeMutableAudioBufferListPointer(audioBufferList)
            guard abl.count >= 2,
                  let leftPtr = abl[0].mData?.assumingMemoryBound(to: Float.self),
                  let rightPtr = abl[1].mData?.assumingMemoryBound(to: Float.self) else {
                isSilence.pointee = true
                return noErr
            }
            isSilence.pointee = false
            var done = 0
            let total = Int(frameCount)
            while done < total {
                let chunk = min(scratchFrames, total - done)
                emu_audio_render(scratch, Int32(chunk))
                for i in 0..<chunk {
                    leftPtr[done + i] = Float(scratch[i * 2]) / 32768.0
                    rightPtr[done + i] = Float(scratch[i * 2 + 1]) / 32768.0
                }
                done += chunk
            }
            return noErr
        }
        self.node = node
        engine.attach(node)
        engine.connect(node, to: engine.mainMixerNode, format: format)
        engine.prepare()
        do {
            try engine.start()
        } catch {
            NSLog("AudioOutput engine: %@", error.localizedDescription)
        }
        NotificationCenter.default.addObserver(
            self, selector: #selector(handleInterruption(_:)),
            name: AVAudioSession.interruptionNotification, object: session)
    }

    /// Stops pulling from the core (game restart / quit). start() can be
    /// called again afterwards.
    func stop() {
        guard started else { return }
        started = false
        engine.stop()
        if let node {
            engine.detach(node)
            self.node = nil
        }
        NotificationCenter.default.removeObserver(
            self, name: AVAudioSession.interruptionNotification, object: nil)
    }

    @objc private func handleInterruption(_ note: Notification) {
        guard let raw = note.userInfo?[AVAudioSessionInterruptionTypeKey] as? UInt,
              AVAudioSession.InterruptionType(rawValue: raw) == .ended else { return }
        try? AVAudioSession.sharedInstance().setActive(true)
        if !engine.isRunning { try? engine.start() }
    }
}
