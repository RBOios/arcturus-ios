# 악튜러스 iOS 포팅

안드로이드 포팅을 iPhone/iPad로 옮기는 작업. 게임 데이터는 포함하지 않는다.

검토와 계획은 [PORTING.md](PORTING.md) 참고.

## 현재 단계: 마일스톤 3 (터치·스틱·저장·미니맵·설정)

- `Core/` — 안드로이드판 C 코어 복사본. 렌더러는 `Core/gfx_ios.m`:
  안드로이드 GLES3 렌더러에서 EGL/AHardwareBuffer만 EAGLContext +
  공유 그룹 텍스처로 교체한 것. 원본은 `gfx_android.c.txt`로 보관
- `App/GLView.swift` — 코어 프레임을 표시 (CADisplayLink).
  화면 비율(비율 유지·정수배·늘리기)과 필터(선명·부드럽게) 설정 반영
- `App/AudioOutput.swift` — AVAudioEngine으로 44.1kHz 스테레오 출력
- `App/ViewController.swift` — 게임 파일 가져오기, 시작, 가상 패드,
  fps/CPU/로그 오버레이. 화면 터치는 마우스(탭=왼쪽 클릭, 드래그,
  두 번째 손가락=오른쪽 클릭), 메뉴에서 빠른 저장/불러오기·슬롯·
  일시정지·미니맵·설정. 백그라운드로 가면 자동 저장, 다음 시작 때 이어하기
- `App/StickView.swift` — 아날로그 스틱(오른쪽 상시, 왼쪽은 설정에서
  십자키와 교체). 스틱 포인터 조작·배속 토글 버튼 포함
- `App/MiniMapView.swift` — 미니맵 오버레이(북쪽 고정/시점 회전, 토글 가능)
- `App/SlotViewController.swift` — 상태 저장 슬롯 1~10, 썸네일·날짜 표시
- `App/SettingsViewController.swift` + `App/Prefs.swift` — 설정 화면과
  UserDefaults 저장: 게임 해상도(다시 시작 필요), 그래픽 선명도, 화면
  비율·필터, 미니맵, NPC 대화 거리, 배속, 음악·효과음 크기, 가상 패드
  크기·투명도·왼쪽 조작, 포인터 속도, 자동 이어하기
- 마일스톤 2(화면·소리·패드)는 GitHub Actions 빌드 성공, 서명 없는 IPA
  생성까지 확인됐다. 실기기 검수는 이 단계에서 한다

## 빌드 (GitHub Actions)

맥이 없어도 된다. 이 폴더를 GitHub 저장소 루트로 올리면
`.github/workflows/build-ios.yml`이 macOS 러너에서 서명 없는 IPA를 만들어
아티팩트(`ArctPort-unsigned-ipa`)로 올린다.

## 설치 (사이드로딩)

서명 없는 IPA는 그대로 설치되지 않는다. 본인 Apple ID로 다시 서명해 넣는 도구가 필요하다.

- AltStore / SideStore (아이폰에서 직접, 무료 Apple ID는 7일마다 재서명)
- Sideloadly (Windows/Mac에서 USB로)

## 게임 파일 넣기

앱 실행 후 "게임 파일 가져오기"로 `Arcturus_Win_261208` 폴더나 그 zip을 고른다.
파일 앱에서 이 앱의 Documents에 넣어도 된다. 첫 실행 때는 색인 생성에 시간이 걸린다.
