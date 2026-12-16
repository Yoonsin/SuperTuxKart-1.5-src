# LAN 빌드 및 배포

저장소 루트의 `LAN-Clients.xlsx`를 작성·저장한 다음 `Deploy-LAN.cmd`를 더블클릭합니다.
Excel 설치나 Python 모듈 없이 PowerShell 5.1과 .NET으로 시트를 직접 읽습니다.
기기 목록 파일이 없으면 `tools/lan-clients.template.xlsx`에서 빈 양식을 복사합니다.

## 기기 목록

`Clients` 시트의 A:D 열에 기기 정보를 적고, **E열 `배포` 체크박스**로 이번에 배포할 기기를 선택합니다. 첫 행의 제목은 유지하세요.
오른쪽 안내·예시는 읽지 않습니다. 다음 주소는 작성 예시입니다.

| IP 주소:포트 | 공유 폴더 주소 | 플랫폼 | 비고 | 배포 |
| --- | --- | --- | --- | --- |
| 192.168.0.20:445 | `\\192.168.0.20\Games` | Windows | 테스트 PC | 체크 |
| 192.168.0.30:37123 | 빈칸 | Android | 테스트 휴대폰 | 해제 |

- 실제 주소를 한 기기당 한 행씩 입력합니다. Windows의 `:445`는 생략할 수 있습니다.
- 플랫폼은 `Windows` 또는 `Android`입니다. 비고는 자유롭게 작성합니다.
- 체크된 행만 배포합니다. 체크 해제·빈칸은 제외되며, 기기 정보는 그대로 보관할 수 있습니다. 모든 체크를 해제하면 빌드·전송 없이 종료합니다.
- E열 체크박스는 2~1000행에 준비되어 있으며 기본은 모두 해제입니다. Microsoft 365 Excel에서 클릭하거나 스페이스 키로 바꿀 수 있습니다. 체크박스를 지원하지 않는 Excel에서는 E열의 `TRUE`(배포)/`FALSE`(제외)를 바꿔도 같습니다.
- 오른쪽 아래 **Android APK 빌드**에서 Release(H27) / Debug(H28) 중 하나만 체크합니다. 기본은 Release이며, 선택한 모든 Android 기기에 공통 적용됩니다. 둘 다 체크하거나 모두 해제하면 Android 빌드·배포를 실행하지 않고 오류를 표시합니다.
- 빈 행은 건너뜁니다. **행 숨김·필터는 배포 제외 기능이 아닙니다.** 제외할 기기는 체크를 해제하세요.
- PC의 IP와 UNC 공유 폴더의 IP가 같아야 합니다. 호스트 이름 대신 IPv4 주소를 씁니다.
- 활성 네트워크 인터페이스와 같은 **사설 IPv4 서브넷**의 기기만 배포합니다. 다른 서브넷/VLAN, 공인 IP, IPv6는 지원하지 않습니다.
- DHCP 예약으로 기기의 IP를 고정하면 편합니다. Android 연결 포트는 바뀔 수 있으므로 연결 실패 시 시트를 수정하세요.

## 최초 한 번 설정

### Windows 수신 PC

1. 예를 들어 `D:\Games` 폴더를 만들고 Windows의 고급 공유에서 `Games`로 공유합니다.
2. 배포를 실행할 Windows 계정에 공유 권한과 파일 시스템의 쓰기/수정 권한을 부여합니다. 방화벽에서 해당 사설 네트워크의 파일 공유를 허용합니다.
3. 송신 PC의 탐색기에서 `\\수신PC의IP\Games`에 접속해 인증하고 파일 생성이 되는지 확인합니다. 비밀번호는 시트에 쓰지 않습니다.
4. 해당 공유 주소를 시트에 입력합니다.

첫 배포에서 공유 폴더 아래 **`SuperTuxKart-LAN`** 폴더를 만들어 실행 파일, DLL, Visual C++ 런타임과 게임 데이터를 복사합니다. 수신 PC는 Windows x64 대상이며 Visual Studio나 소스코드는 필요 없습니다.
설치 후 수신 PC에서 `SuperTuxKart-LAN\supertuxkart.exe`를 실행합니다. Windows의 앱 목록에 등록하는 설치 프로그램 방식이 아닌 포터블 설치입니다.
업데이트할 때 게임을 종료하세요. 파일이 잠겨 있으면 해당 기기는 실패로 기록되고 나머지 기기는 계속 진행합니다.

### Android 수신 기기

Android 11 이상에서 개발자 옵션의 **무선 디버깅**을 켭니다. 송신 PC와 같은 Wi-Fi에 연결합니다.

1. **페어링 코드로 기기 페어링** 화면의 주소·포트로 최초 한 번 실행합니다. 코드 입력은 ADB 프롬프트에서 합니다.

   ```powershell
   & "$env:ANDROID_SDK_ROOT\platform-tools\adb.exe" pair 192.168.0.30:페어링포트
   ```

2. 시트에는 무선 디버깅 **기본 화면의 IP 주소 및 포트**를 입력합니다. 페어링 포트와 다릅니다.
3. 이후 배포는 `adb connect` 및 `adb -s IP:포트 install -r -g APK`로 진행합니다.

`install -r -g`는 앱이 없으면 설치하고, 있으면 데이터를 유지해 업데이트하며 런타임 권한을 부여합니다. 앱 ID와 서명 키가 기존 설치와 같아야 합니다.
서명 불일치·버전 다운그레이드가 발생하면 실패를 표시합니다. 기존 앱을 자동 삭제하지 않습니다.

## 빌드 및 실행 옵션

기본 동작은 시트에서 체크한 기기의 플랫폼만 빌드한 뒤 선택한 기기들에 배포하는 것입니다.

- Windows: `cmake --build build --config Release --parallel`. 기존 CMake 구성을 재사용합니다.
- Android: 기존 Git Bash 로그인·대화형 환경을 불러오고, 선택에 따라 `BUILD_TYPE=Release ./make.sh` 또는 `BUILD_TYPE=Debug ./make.sh`를 **android 폴더에서** 실행합니다. Gradle을 직접 호출하지 않습니다. `make.sh`의 SDK·NDK·서명·아키텍처·버전 설정과 소스/리소스 생성 절차를 그대로 따릅니다.
- Release는 `android/build/outputs/apk/release/android-release.apk`, Debug는 `android/build/outputs/apk/debug/android-debug.apk`를 설치합니다. 패키지명도 `make.sh`를 따르므로 기본 Release와 Debug는 별도 앱입니다.
- Windows 배포는 `build/bin/Release`와 전체 `data`를 사용하고 Visual Studio의 x64 CRT DLL을 함께 복사합니다. Release 빌드를 권장합니다.
- Android 환경 변수는 기존 Git Bash 프로필 또는 배포 버튼을 실행한 셸에서 상속합니다. Release 서명 키·암호를 시트에 입력하지 않습니다. 새 Git Bash에서 `make.sh`가 정상 작동하도록 기존 설정을 유지하세요.
- `make.sh`가 이전 APK를 남긴 채 오류로 끝나는 경우를 막기 위해 기존 선택 APK를 임시 보관하고 새 APK가 생성되는지 확인합니다. 실패하면 이전 APK를 복구하고 배포하지 않습니다.
- 플랫폼 하나의 빌드가 실패해도 다른 플랫폼의 빌드·배포는 계속합니다. 실패한 플랫폼의 이전 결과물을 대신 배포하지 않습니다.

명령 프롬프트에서 실행하거나 바로가기의 대상 뒤에 옵션을 붙일 수 있습니다.

```bat
Deploy-LAN.cmd -Plan
Deploy-LAN.cmd -SkipBuild
Deploy-LAN.cmd -WindowsBuildDirectory build -Configuration RelWithDebInfo
Deploy-LAN.cmd -AndroidConfiguration Debug
Deploy-LAN.cmd -BashPath "C:\Program Files\Git\bin\bash.exe"
```

- `-Plan`: 시트·LAN 주소 검증과 대상 표시만 수행합니다. 빌드·네트워크 연결·복사를 하지 않습니다.
- `-SkipBuild`: 이미 만들어진 실행 파일과 APK를 바로 배포합니다.
- `-Clients 경로`: 다른 기기 목록 워크북을 사용합니다.
- `-AndroidConfiguration Release|Debug`: 이번 실행에서 시트의 Android 빌드 선택을 덮어씁니다. 생략하면 시트의 체크박스를 사용합니다.
- `-BashPath 경로`: 기존 `make.sh`를 실행하는 Bash를 지정합니다. 기본은 Program Files의 Git Bash입니다.
- `-AndroidApk 경로`: 기본 Release/Debug 출력 경로 대신 사용자 지정 APK를 사용합니다. 빌드 시 해당 경로에 새 APK가 생성되어야 합니다.
- `-AdbPath 경로`: ADB를 직접 지정합니다. 기본은 Android SDK 환경 변수 또는 PATH에서 찾습니다.

파일 복사는 변경·추가된 파일을 갱신하며 수신 폴더의 기존 다른 파일은 삭제하지 않습니다. 중단된 배포는 다시 실행하면 누락 파일을 보충합니다.
여러 파일의 갱신은 순차적이므로 배포 완료 후 게임을 실행하세요. Android APK는 변경 시 전체 설치 패키지가 전송됩니다.
기기별 결과는 `out/lan-deploy/results-날짜-시간.csv`에 기록됩니다. 실패·건너뜀을 포함하면 종료 코드는 1입니다.

자체 검증:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools\test_lan_deploy.ps1
```

실제 기기와 통신하지 않고 LAN 주소 검증, XLSX·체크박스 읽기, 선택 기기만 배포, 전체 해제 시 아무 작업도 하지 않기, 로컬 파일 최초 복사·갱신, ADB 명령과 실패 후 계속 처리를 확인합니다.
