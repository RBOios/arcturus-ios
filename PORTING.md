# 악튜러스 iOS 포팅 검토 (2026-12-17)

원본: `../android-port/` (arctport v1.2.1, 몽글님 원작 포팅을 PiTC가 이어받은 버전)
게임 데이터: `../extracted/Arcturus_86b95_261208/` (앱에 포함하지 않음)

## 구조 요약

안드로이드 포팅은 네이티브 재작성이 아니라 **x86 에뮬레이터 + Win32/DirectDraw HLE**다.
원본 `ArcExe.exe`를 그대로 실행한다.

- `src/core/*.c` — 플랫폼 독립적인 C 코어 (x86 인터프리터 `cpu.c`, ARM64 JIT `jit_arm64.c`,
  Win32 HLE `hle.c`/`kernel.c`/`user.c`, DirectDraw/D3D3 흉내 `d3d.c`, zip/폴더 VFS `vfs.c`,
  패드 층 `pad.c`, 미니맵·퀘스트·대화 거리 등 편의 기능, Indeo5 디코더)
- `src/core/gfx.c` — GLES3 렌더러. **EGL + AHardwareBuffer**로 UI 스레드에 프레임을 넘김 (안드로이드 전용)
- `src/android/` — Java UI 9개 파일 (가상 패드, 메뉴, 설정, 경로 선택, 미니맵) + JNI 글루
- 프론트엔드 인터페이스는 `src/core/api.h` 하나로 정리돼 있음 (`emu_init/start/pad_*/audio_render/...`)

## iOS에서 그대로 쓸 수 있는 것

- 코어 C 전체 (pthread, mmap, clock_gettime 등 POSIX). zlib은 iOS SDK에 포함
- VFS: 게임 폴더와 zip 둘 다 읽음. 세이브 오버레이 구조도 그대로
- 오디오: `emu_audio_render`가 44.1kHz 스테레오 PCM을 당겨가는 방식이라 AVAudioEngine/AudioUnit에 바로 연결 가능
- 패드 입력 층(`pad.c`)과 버튼 기능 체계는 코어에 있어 UI만 다시 그리면 됨

## 바꿔야 하는 것 (난이도 순)

1. **JIT 사용 불가 — 가장 큰 변수**
   iOS는 앱이 실행 가능한 메모리를 만들 수 없어 `jit_arm64.c`의 RWX mmap이 실패한다.
   다행히 코어는 JIT 실패 시 인터프리터로 자동 폴백한다(`emu.c`: `if (!jit_init()) cpu_use_jit = 0`).
   즉 **동작은 하지만 속도가 미지수**다. 2000년 게임(640x480)이라 최신 아이폰 인터프리터로
   버틸 가능성이 있지만, 실기기에서 재보기 전에는 단정할 수 없다.
   느리면 인터프리터 최적화(디스패치 개선 등)가 다음 단계다.
2. **렌더러 프레임 전달 (`gfx.c`)**
   EGL/AHardwareBuffer → iOS용으로 교체. 1단계는 OpenGL ES 3(EAGLContext, deprecated지만 동작함)
   공유 컨텍스트로 텍스처를 UI에 넘기는 방식이 셰이더·드로우 코드를 거의 그대로 재사용한다.
   장기적으로는 Metal 재작성이 정석이지만 처음부터 할 필요는 없다.
3. **UI 전체 재작성 (Java → Swift/UIKit)**
   가상 패드, 앱 메뉴, 설정, 미니맵, 경로 선택 화면. 기능 명세는 안드로이드판이 그대로 기준이 된다.
4. **게임 파일 가져오기**
   iOS 샌드박스 때문에 SD카드 경로를 직접 못 읽는다. 파일 앱에서 zip/폴더를 가져와
   앱 컨테이너에 복사하거나, 보안 범위 북마크로 참조하는 방식으로 바꾼다.
5. **메모리 예약 확인**
   코어는 게스트 주소 공간용으로 4GB를 예약(mmap PROT_NONE)하고 512MB를 RW로 연다.
   iOS에서 예약 자체는 가능할 것으로 보이나 실기기 확인이 필요하다.

## 빌드·배포 조건

- 사용자에게 Mac은 없고 iPhone/iPad가 있다. **빌드는 GitHub Actions macOS 러너**로 한다.
  `.github/workflows/build-ios.yml`이 XcodeGen으로 프로젝트를 만들고 서명 없는 IPA를
  아티팩트로 올린다. 이 작업 환경(Linux)에서는 iOS 빌드와 실기기 검수를 할 수 없다.
- 서명 없는 IPA는 AltStore/SideStore/Sideloadly로 본인 Apple ID 서명을 입혀 설치한다.
  무료 Apple ID는 7일마다 재서명. 앱스토어 배포는 원본 게임 권리 문제로 전제하지 않는다.

## 마일스톤 1 준비 상태 (2026-12-17)

- `Core/`에 코어 복사본, `gfx.c`는 헤드리스 스텁 `gfx_ios_stub.c`로 교체
  (60Hz 페이싱 + fps 카운트만 하고 그리지 않음)
- `App/` Swift 최소 UI: 게임 가져오기, 시작, fps/CPU/로그, 임시 패드 버튼, 무음 오디오 풀
- `project.yml`(XcodeGen), 워크플로, `.gitignore`(게임 데이터 커밋 방지) 작성
- 호스트(Linux x86_64, 인터프리터)에서 코어+스텁 컴파일·링크 확인.
  실제 게임 폴더로 헤드리스 실행해 로딩 후 **60fps, CPU 2%** 도달 확인.
  단, 로딩에 약 16초 걸렸고 인터프리터는 이 호스트에서 약 83 MIPS였다.
  아이폰 실기기 수치는 IPA를 설치해 재야 한다. Swift/iOS SDK 부분은 아직 미검증.

## 진행 순서 제안

1. Xcode 프로젝트 뼈대 + 코어 컴파일 (gfx는 스텁) → 실기기에서 인터프리터 속도부터 측정
2. EAGL 렌더러 연결 → 타이틀·인게임 화면 확인
3. 오디오, 가상 패드 최소 구성 → 플레이 가능 상태
4. 메뉴·설정·미니맵·세이브 슬롯 등 안드로이드판 기능 이식
