# Screen Annotator 개발

이 폴더는 Screen Annotator의 C++ 소스와 테스트를 담습니다. 배포할 실행 파일은 레포의 [플러그인 폴더](../../plugins/screen-annotator/)에 빌드됩니다.

x64 Windows의 Visual Studio C++ 빌드 도구와 Windows SDK가 필요합니다. 레포 루트에서 실행합니다.

```bat
tools\screen-annotator\build.cmd
node tools\screen-annotator\tests\smoke.cjs
powershell -NoProfile -ExecutionPolicy Bypass -File tools\screen-annotator\tests\desktop.ps1
```

데스크톱 검사는 별도 테스트 창을 잠깐 열어 캡처, 주석 위치와 창 이동 추적, 포인터 통과 및 포커스 유지를 확인합니다.
