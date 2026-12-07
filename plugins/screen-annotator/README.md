# Screen Annotator

Windows 화면에서 열린 앱을 확인하고, 지정한 영역에 동그라미와 짧은 메모를 표시하는 로컬 Codex 플러그인입니다.

## 사용

1. Windows의 로컬 Codex에서 Agent Factory 마켓플레이스를 열고 **Screen Annotator**를 설치합니다.
2. 새 Codex 세션에서 “열린 Excel에서 인쇄 영역 메뉴가 어디 있는지 화면에 표시해줘”처럼 요청합니다.
3. “표시를 지워줘”라고 요청하거나 다음 표시를 그리면 기존 표시가 사라집니다.

Codex가 번들에 있는 x64 실행 파일을 시작합니다. Windows 10 버전 2004 이상에서 Windows Graphics Capture를 사용할 수 있는 데스크톱 세션이 필요합니다.

CLI에서는 레포 루트에서 아래 명령으로 같은 로컬 마켓플레이스를 설치할 수 있습니다.

```text
codex plugin marketplace add .
codex plugin add screen-annotator@leecmn20-em-agent-factory
```

## MCP 도구

| 도구 | 동작 |
| --- | --- |
| `inspect_window` | 앱 이름이나 창 제목으로 찾아 대상 창의 이미지 한 장과 `frame_id`, 이미지 너비·높이를 반환합니다. 후보가 여러 개면 제목과 `window_id` 목록을 반환합니다. |
| `annotate` | `frame_id`, 이미지 기준 픽셀 좌표 `box: [x, y, width, height]`, 한 줄 `comment`를 받아 동그라미와 메모를 표시합니다. |
| `clear` | 현재 표시를 제거합니다. |

표시는 마우스 입력을 통과시키며 키보드 포커스를 가져오지 않습니다. 새 표시가 기존 표시를 교체합니다. 대상 창을 움직이면 표시가 창과 함께 이동합니다. 창이 숨겨지거나 크기·화면 배율이 바뀌면 표시가 지워집니다. 대상 창이 연속 10분 동안 포커스를 받지 않으면 표시를 지우고 창 감시를 종료합니다. 10분 안에 창으로 돌아오면 시간이 초기화됩니다. 앱 안에서 스크롤하거나 같은 창의 내용이 바뀌면 다시 검사해 새 위치를 지정합니다.

## 빌드 및 확인

Visual Studio C++ 빌드 도구와 Windows SDK가 있는 x64 Windows에서 실행합니다.

```bat
plugins\screen-annotator\build.cmd
node plugins\screen-annotator\tests\smoke.cjs
powershell -NoProfile -ExecutionPolicy Bypass -File plugins\screen-annotator\tests\desktop.ps1
```

데스크톱 검사는 별도 테스트 창을 잠깐 열어 캡처, 주석 위치와 창 이동 추적, 포인터 통과 및 포커스 유지를 확인합니다.
