# XGWX 컨테이너 작성

### 계층과 헤더 필드

확인한 프로파일은 평문 XML이나 일반 ZIP 파일이 아니다.

```text
0 ........................................ 137 : 네이티브 헤더
138 ...................... 138 + stored_len - 1 : 프로젝트 XML GZIP + 0~3바이트 패딩
138 + stored_len ........................ EOF : 보조 인덱스·메타데이터·보호 관련 꼬리

XML / Program / Body / LDRoutine / ProgramData
    Base64(BZIP2(LD 바이너리))
```

| 위치 | 형식 | 작성 규칙 |
| --- | --- | --- |
| 0 | `XG` 시그니처 | 확인한 프로파일의 필요조건이며 이것만으로 호환성을 판정하지 않는다. |
| 64 | little-endian uint32 | `stored_len + sum(stored_payload)`로 다시 계산한다. |
| 134 | little-endian uint32 | GZIP 자체 길이가 아니라 **4바이트 정렬 패딩을 포함한 저장 길이**다. |
| 138 | GZIP 시작 | 이 프로파일에서 확인한 위치다. 다른 파일에 강제로 적용하지 않는다. |

```text
stored_len = (len(gzip_bytes) + 3) & ~3
stored_payload = gzip_bytes + zero_padding
tail_start = 138 + stored_len
```

패딩 길이는 항상 2가 아니다. 0·1·2·3 중 압축 결과에 따라 달라진다. GZIP 디코더가 반환한 실제 압축 끝과 꼬리 시작을 구분한다. 길이만 고치고 체크섬을 이전 값으로 남기는 것은 실제 파일 열기 실패를 일으킨 결함이다.

### 컨테이너 읽기·재조립 코드

다음 함수는 **위 프로파일의 컨테이너 계층만** 처리한다. CPU 호환성, LD 객체, 인덱스 의미, 보호 메타데이터의 적합성은 별도 확인 대상이다. 지원 여부 판정은 `assert`에 맡기지 않고 예외로 중단한다.

```python
import gzip
import struct
import xml.etree.ElementTree as ET
import zlib


def read_xgwx(data):
    if len(data) < 138 or data[:2] != b"XG":
        raise ValueError("Unsupported XGWX container")
    if data[138:141] != b"\x1f\x8b\x08":
        raise ValueError("Unsupported project GZIP location")
    decoder = zlib.decompressobj(31)
    xml = decoder.decompress(data[138:])
    if not decoder.eof:
        raise ValueError("Incomplete GZIP member")
    compressed_end = len(data) - len(decoder.unused_data)
    stored_len = struct.unpack_from("<I", data, 134)[0]
    tail_start = 138 + stored_len
    actual_len = compressed_end - 138
    if stored_len != ((actual_len + 3) & ~3) or tail_start > len(data):
        raise ValueError("Invalid stored length or alignment")
    if data[compressed_end:tail_start] != b"\x00" * (stored_len - actual_len):
        raise ValueError("Invalid GZIP padding")
    if struct.unpack_from("<I", data, 64)[0] != stored_len + sum(data[138:tail_start]):
        raise ValueError("Header checksum mismatch")
    if ET.fromstring(xml).tag.rsplit("}", 1)[-1] != "Project":
        raise ValueError("GZIP member is not project XML")
    return xml, data[tail_start:]


def replace_xgwx_xml(original, xml):
    _, tail = read_xgwx(original)
    if ET.fromstring(xml).tag.rsplit("}", 1)[-1] != "Project":
        raise ValueError("Replacement is not project XML")
    compressed = gzip.compress(xml, mtime=0)
    stored_len = (len(compressed) + 3) & ~3
    payload = compressed + b"\x00" * (stored_len - len(compressed))
    header = bytearray(original[:138])
    struct.pack_into("<I", header, 134, stored_len)
    struct.pack_into("<I", header, 64, stored_len + sum(payload))
    candidate = bytes(header) + payload + tail
    checked_xml, checked_tail = read_xgwx(candidate)
    if checked_xml != xml or checked_tail != tail:
        raise ValueError("Container roundtrip mismatch")
    return candidate
```

표준 GZIP CRC·ISIZE는 `gzip.compress`가 구성한다. XGWX 오프셋64의 검증값과 GZIP CRC를 같은 값으로 취급하지 않는다. 보조 인덱스의 CRC·절대 오프셋 갱신까지 이 코드가 수행한다고 주장하지 않는다.

### XML과 꼬리의 취급

- `ProgramData`의 `Version="LD VER 1.1"`, `Compressed="1"`, 네임스페이스·기타 속성을 보존한다. 샘플에 없던 `BinaryEncoded` 같은 속성을 필수 필드로 만들어 넣지 않는다.
- Base64 해제 → BZIP2 해제 → LD 수정 → BZIP2 압축 → Base64 → XML → GZIP → 헤더 갱신 순서로 구성한다.
- 여러 프로그램이 있으면 이름·ID·태스크 대응으로 정확히 선택한다. 첫 `ProgramData` 하나만 무조건 바꾸지 않는다.
- XML 재직렬화 시 네임스페이스 접두어와 QName 값의 참조를 보존한다. 하나의 고유한 Base64 텍스트만 바꿀 수 있으면 원문을 유지하는 제한적 치환도 가능하다. 전체 파일의 무차별 문자열 치환은 사용하지 않는다.
- 프로그램을 추가하거나 이름·GUID를 바꿀 때는 태스크·문서·할당 참조도 확인한다. 기존 프로그램 본문만 수정할 수 있는 작성기를 프로그램 추가 작성기로 확대하지 않는다.
- 꼬리를 정확한 경계에서 보존해도 검색 인덱스가 새 회로와 동기화된다는 보장은 없다. 최종본은 XG5000에서 다른 이름 저장 후 닫고 재열어, 네이티브 부가정보를 재작성·확인한다.
- 원본 보안·암호화·서명 영역을 임의 제거하거나 보호를 우회하지 않는다. 보호된 프로젝트는 지원되는 XG5000 경로를 사용한다.

## 근거와 지식 갱신

바이너리 값의 근거는 XG5000 4.82.1.0 네이티브 저장본의 바이트 대조다.

- 기준 저장본: 9,077바이트, SHA-256 `3e7ca34b2f668828ea0698b5b331de36d12a5f34bb79f387232394e70b0400fd`. XML GZIP 6,660바이트, LD 4,283바이트. 헤더 검증값860748. TON ID913과 객체 단위 왕복을 확인했다.
- MOV·비교 저장본: 6,560바이트, SHA-256 `f8ea15319d907d845fea57307bcd22975e49c89a7fa5cfdd599e4c13ad64239e`. GZIP 5,476바이트, LD 688바이트·3네트워크의 완전한 바이트 왕복을 확인했다.
- TMR·타이머 RST 저장본: 6,321바이트, SHA-256 `1ab79b68a6524563ed20afecf25ce77ab03aac6d884bbcf5939d2d52f2c21fe0`. XG5000 4.82.1.0, `LD VER 1.1`; LD356바이트·2네트워크의 전체 바이트 왕복을 확인했다. `M00010 → TMR T0001 10`의 함수 ID917·자식·핀과 `M00011 → RST T0001`의 type17 코일을 직접 대조했다. 문서의 TMR 작성 코드도 원본 LD와 바이트 단위로 일치한다. 이 추가 예제의 앱 열기·프로그램 검사·저장 후 재열기·실기 검증은 수행하지 않았다.
- 헤더 계산은 정상 저장본5개에서 대조했고 패딩이0 또는2인 원본도 관찰했다. 새 압축 결과의0~3 패딩을 매번 계산한다. 다른 파일군의 보편 규칙으로 확장하지 않는다.
- 위 방식으로 만든 직렬 순서 제어 파일의 XG5000 로드를 사용자가 확인했고, 다른 개정판의 실제 PC/PLC 로그에서 요청 소비·이동 완료·타이머 전이를 관측했다. 이 사실은 모든 CPU·명령·향후 생성 파일의 성공 보장이 아니다.

이 해시는 **형식 근거를 식별하기 위한 값**이며 새 작업에 해당 프로젝트 원본이 반드시 필요하다는 뜻이 아니다. 이 문서의 코드와 스키마는 독립적으로 사용할 수 있지만, 새로운 대상의 호환 프로젝트와 미확인 컴포넌트 예제는 새로 확보한다.

공식 동작·편집 기준:

- [LS ELECTRIC XG5000 사용설명서](https://sol.ls-electric.com/uploads/document/16400519588860/XG5000_Manual_V2.8_202005_KR.pdf), IL 명령 입력·프로젝트 저장·프로그램 검사. 메뉴 위치는 실제 설치 버전에서 확인한다.
- [LS ELECTRIC XGK/XGB 명령어 매뉴얼](https://sol.ls-electric.com/uploads/document/16411828568550/XGK_XGB_Instruction_Manual_202012_V2.9_EN.pdf), §4.9 타이머의 동작·단위·초기화. 최신 대상 CPU의 차이가 있으면 해당 매뉴얼을 우선한다.
- [LS ELECTRIC XGK 초급 자료](https://sol.ls-electric.com/uploads/document/16572866006190/XGK%2B%EC%B4%88%EA%B8%89%28V21%29.pdf), P 워드/비트 표기.

새 형식이나 명령을 추가할 때는 XG5000 버전·CPU·원본 해시, 원본 바이트 왕복, 최소 변경 전후, 실제 앱 확인 범위를 근거로 붙인다. 실패 사례의 추측을 확정된 작성 규칙으로 올리지 않는다.
