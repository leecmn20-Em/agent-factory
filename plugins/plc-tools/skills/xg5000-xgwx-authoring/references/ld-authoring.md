# LD 네이티브 컴포넌트 작성

컨테이너 읽기·재조립 함수는 [XGWX 컨테이너 작성](xgwx-container.md)에 있다. 실제 파일 작성 예제는 그 함수와 아래 코덱을 같은 Python 모듈에서 사용한다.

## LD VER 1.1 객체 작성

### 레코드 배치

정수는 little-endian이다. 아래는 확인된 **직렬 접점·배선·코일·3인자 응용 명령**의 스키마다. 미확인 분기·설명문·장문 문자열을 건너뛰어 파싱 성공으로 처리하지 않는다.

| 레코드 | 순서 |
| --- | --- |
| LD 헤더 | `flags:u32, height:u16, network_count:u16` |
| 네트워크 | `id:u32, unknown:u32, row_count:u16`, 이어 행들 |
| 행 | `id:u32, marker:u8, type:u32, meta:6×u32, object_count:u16`, 이어 객체들 |
| 일반 객체 시작 | `marker:u8, type:u32` |
| 일반 객체 공통부 | `position:u32, flags:u32, reserved:u16` |
| 배선 type2의 나머지 | `end_position:u32` |
| 접점·코일의 나머지 | MFC 문자열 하나 |
| 응용 명령 type34의 나머지 | `function_id:u32, combined_string, child_count:u16`, 이어 자식 인자들 |
| 각 자식 인자 | `position:u32, flags:u32, reserved:u16, MFC 문자열` |
| 보조 핀 type35/36 | 객체 시작 뒤 **`position:u32`만**. 일반 객체 공통부를 붙이지 않는다. |

관찰된 행 marker는 `FF`, type은 `67(0x43)`이다. 행 meta의 6필드를 전부 좌표로 취급하지 않는다. 의미가 확인되지 않은 앞부분은 호환 템플릿에서 보존한다.

짧은 MFC 문자열은 `FF FE FF + length:u8 + UTF-16LE`이다. `length`는 바이트 수나 Python 문자 수가 아니라 **UTF-16 코드 단위 수**다. `len(text.encode('utf-16-le')) // 2`로 계산한다. 길이255 이상을 나타내는 확장 형식은 여기서 지원하지 않는다.

### 좌표·행 재배치

```text
position = row * 1024 + column
row = position // 1024
column = position % 1024
```

관찰 예: 같은 열88의 연속 행은 `88, 1112, 2136`이다. 차이는 **1024**다. `(row << 8) | column`로 바꾸면 논리 행 번호와 맞지 않는다.

행을 이동할 때 객체 위치만 바꾸지 말고 **블록 자식 인자, 보조 핀, 배선 끝점, 행 메타데이터의 위치 필드**를 함께 이동한다. 확인한 직렬 행에서는 meta의 인덱스3·4·5가 위치를 담는다. 새 입력 접점을 추가하면 meta[5]도 실제 마지막 조건 위치로 갱신한다. 모든 필드에 무조건 행 델타를 더하지 않는다.

### 지원 객체 코덱

다음 코덱은 미지원 타입과 잔여 바이트에서 중단한다. 원본 샘플의 `encode(decode(raw)) == raw`를 확인한 뒤 작성에 사용한다. 이 왕복은 네이티브 앱 검증을 대신하지 않는다.

아래 근거의 **688바이트 MOV·비교 원본은 전체 왕복이 가능**하다. **4,283바이트 기준 원본에는 미지원 분기 객체가 있어 이 코덱으로 전체 파싱하지 못한다.** 그 원본에서 확인한 것은 TON 등의 객체 단위 왕복이다. 전체 파싱이 실패한 원본을 미해석 부분까지 다시 써서 사용하지 않는다.

```python
import struct


def mfc_string(text):
    encoded = text.encode("utf-16-le")
    units = len(encoded) // 2
    if units >= 255:
        raise ValueError("Unsupported extended MFC string")
    return b"\xff\xfe\xff" + bytes([units]) + encoded


class LDReader:
    def __init__(self, data):
        self.data, self.pos = data, 0

    def take(self, count):
        result = self.data[self.pos:self.pos + count]
        if len(result) != count:
            raise ValueError(f"Truncated LD at {self.pos}")
        self.pos += count
        return result

    def number(self, fmt):
        return struct.unpack("<" + fmt, self.take(struct.calcsize("<" + fmt)))[0]

    def string(self):
        if self.take(3) != b"\xff\xfe\xff":
            raise ValueError("Unsupported MFC string marker")
        units = self.number("B")
        if units == 255:
            raise ValueError("Unsupported extended MFC string")
        return self.take(units * 2).decode("utf-16-le")

    def operand(self):
        return dict(position=self.number("I"), flags=self.number("I"),
                    reserved=self.number("H"), text=self.string())

    def object(self):
        obj = dict(marker=self.number("B"), type=self.number("I"))
        if obj["type"] in (35, 36):
            obj["position"] = self.number("I")
            return obj
        if obj["type"] not in (2, 6, 7, 14, 16, 17, 34):
            raise ValueError(f"Unsupported LD object {obj['type']} at {self.pos - 5}")
        obj.update(position=self.number("I"), flags=self.number("I"), reserved=self.number("H"))
        if obj["type"] == 2:
            obj["end"] = self.number("I")
        elif obj["type"] == 34:
            obj["function_id"] = self.number("I")
            obj["text"] = self.string()
            obj["children"] = [self.operand() for _ in range(self.number("H"))]
        else:
            obj["text"] = self.string()
        return obj


def ld_decode(raw):
    reader = LDReader(raw)
    result = dict(flags=reader.number("I"), height=reader.number("H"), networks=[])
    for _ in range(reader.number("H")):
        net = dict(id=reader.number("I"), unknown=reader.number("I"), rows=[])
        for _ in range(reader.number("H")):
            row = dict(id=reader.number("I"), marker=reader.number("B"), type=reader.number("I"))
            if row["marker"] != 255 or row["type"] != 67:
                raise ValueError("Unsupported LD row")
            row["meta"] = [reader.number("I") for _ in range(6)]
            row["objects"] = [reader.object() for _ in range(reader.number("H"))]
            net["rows"].append(row)
        result["networks"].append(net)
    if reader.pos != len(raw):
        raise ValueError(f"Unparsed LD bytes: {len(raw) - reader.pos}")
    return result


def ld_operand(obj):
    return struct.pack("<IIH", obj["position"], obj["flags"], obj["reserved"]) + mfc_string(obj["text"])


def ld_object(obj):
    data = struct.pack("<BI", obj["marker"], obj["type"])
    if obj["type"] in (35, 36):
        return data + struct.pack("<I", obj["position"])
    if obj["type"] not in (2, 6, 7, 14, 16, 17, 34):
        raise ValueError(f"Unsupported LD object {obj['type']}")
    data += struct.pack("<IIH", obj["position"], obj["flags"], obj["reserved"])
    if obj["type"] == 2:
        return data + struct.pack("<I", obj["end"])
    if obj["type"] == 34:
        data += struct.pack("<I", obj["function_id"]) + mfc_string(obj["text"])
        return data + struct.pack("<H", len(obj["children"])) + b"".join(ld_operand(c) for c in obj["children"])
    return data + mfc_string(obj["text"])


def ld_encode(ladder):
    output = bytearray(struct.pack("<IHH", ladder["flags"], ladder["height"], len(ladder["networks"])))
    for net in ladder["networks"]:
        output += struct.pack("<IIH", net["id"], net["unknown"], len(net["rows"]))
        for row in net["rows"]:
            output += struct.pack("<IBI6IH", row["id"], row["marker"], row["type"],
                                  *row["meta"], len(row["objects"]))
            output += b"".join(ld_object(obj) for obj in row["objects"])
    return bytes(output)
```

네트워크 수와 전체 행 수는 다르다. 1네트워크1행인 작성 예에서만 `height == network_count`가 된다. 여러 행·분기를 포함한 원본에 이 관계를 강제하지 않는다.

## 컴포넌트별 실제 작성법

다음 값은 위 프로파일의 관찰값이다. 타입·명령 ID를 다른 CPU·버전의 전역 상수로 취급하지 않는다.

| 요소 | type / function ID | 작성 내용 |
| --- | --- | --- |
| A접점 | 6 | marker255, flags1, reserved0, 디바이스 문자열. 논리1일 때 도통한다. |
| B접점 | 7 | A접점과 같은 기본 배치, type만7. 논리0일 때 도통한다. |
| OUT 코일 | 14 | marker255, flags`0x200001`, reserved0, 목적 디바이스. 조건의 ON/OFF를 매 스캔 반영한다. |
| SET 코일 | 16 | 위 코일 배치. 조건 성립 때 저장하며 해제 회로를 따로 설계한다. |
| RST 코일 | 17 | 위 코일 배치. SET과 함께 쓸 때 동일 스캔의 실행 순서도 확인한다. |
| 수평 배선 | 2 | marker255, flags0, reserved0, 시작 위치와 끝 위치. 문자열 없음. |
| 워드 등가 비교 `=` | 34 / **1254** | 결합 문자열 `=,D02000,1111`, 자식 `["=", "D02000", "1111"]`, 핀35·36. |
| MOV | 34 / **148** | 결합 문자열 `MOV,123,D02000`, 자식 `["MOV", "123", "D02000"]`, 핀35·36. |
| TON | 34 / **913** | 결합 문자열 `TON,T0001,10`, 자식 `["TON", "T0001", "10"]`, 핀35·36. |
| TMR | 34 / **917** | 결합 문자열 `TMR,T0001,10`, 자식 `["TMR", "T0001", "10"]`, 핀35·36. |

**MOV는 원본값을 목적 워드에 복사한다.** 값123은 상수이며 `D02000`은 목적지다. D 워드 비교와 32비트 더블워드 비교는 다르다. 위 ID1254로 모든 비트폭·부호·데이터형의 비교를 만들지 않는다.

### 응용 명령의 세부 필드

- 공통 marker는0, type34다. 입력 조건인 등가 비교는 flags1, 자식 flags `[1,0,0]`으로 관찰됐다.
- 출력 측 MOV·TON·TMR는 각각 네이티브 예제로 확인했으며 flags`0x200001`, 자식 flags `[0x200001,0x200000,0x200000]`, reserved0이었다.
- 자식 위치는 블록 시작 `x, x+3, x+6`이다. 전체 결합 문자열과 모든 자식 문자열을 같이 갱신한다.
- 두 보조 핀은 각각 `{marker:1,type:35,position:x}`, `{marker:2,type:36,position:x}`다. 블록 바로 뒤에 이어 둔다.
- MOV·TON·TMR는 각각 확인한 네이티브 명령 템플릿으로 다룬다. 아래 TMR 예제도 실제 저장본에서 별도로 대조한 것이다. 이 세 명령의 배치가 같다는 사실을 미확인 명령에 일반화하지 않는다.

### TMR와 타이머 RST 작성 예

`TMR`는 아래 형식을 네이티브 저장 예제에서 직접 확인했다. `TON`의 이름만 바꿔 유추한 값이 아니다. 함수 ID는 **917**, 결합 문자열은 `TMR,T0001,10`이다. 출력 블록·자식 flags와 보조 핀은 위 출력 명령 배치와 같다.

같은 예제의 `RST T0001`은 **응용 함수가 아닌 type17 코일**이다. marker255, flags`0x200001`, reserved0, 목적 문자열 `T0001`이며 자식 인자·함수 ID·보조 핀을 붙이지 않는다. 타이머 접점은 type6/7의 디바이스 문자열로 읽고, 타이머 명령은 type34 블록으로 작성한다.

다음 코드는 위 코덱과 함께 실행하며, 원본과 동일한 두 렁의 LD 구조를 만든다. 주소·설정값은 대상 CPU의 유효 범위와 시간 단위를 확인한 뒤 바꾼다.

```python
def internal_tmr_example():
    # M00010 -> TMR T0001 10
    timer = dict(marker=0, type=34, position=88, flags=0x200001, reserved=0,
                 function_id=917, text="TMR,T0001,10", children=[
                     dict(position=88, flags=0x200001, reserved=0, text="TMR"),
                     dict(position=91, flags=0x200000, reserved=0, text="T0001"),
                     dict(position=94, flags=0x200000, reserved=0, text="10")])
    first = dict(id=0, marker=255, type=67, meta=[0,0,39,88,94,1], objects=[
        dict(marker=255, type=6, position=1, flags=1, reserved=0, text="M00010"),
        dict(marker=255, type=2, position=4, flags=0, reserved=0, end=85),
        timer, dict(marker=1, type=35, position=88), dict(marker=2, type=36, position=88)])
    # M00011 -> RST T0001; row 1 has an offset of 1024.
    second = dict(id=1, marker=255, type=67, meta=[0,0,39,1118,1118,1025], objects=[
        dict(marker=255, type=6, position=1025, flags=1, reserved=0, text="M00011"),
        dict(marker=255, type=2, position=1028, flags=0, reserved=0, end=1115),
        dict(marker=255, type=17, position=1118, flags=0x200001, reserved=0, text="T0001")])
    return dict(flags=0, height=2, networks=[
        dict(id=0, unknown=0, rows=[first]), dict(id=1, unknown=0, rows=[second])])
```

`ld_encode(internal_tmr_example())`은 근거에 기록한356바이트 저장 예제와 바이트 단위로 일치한다. 이 LD를 파일에 넣을 때는 아래 MOV 파일 작성 예제의 `ladder` 구성 부분을 대체하고, 컨테이너·ProgramData 재조립과 별도 경로 저장 절차를 그대로 적용한다. 이 일치는 앱 열기·검사나 실제 타이머 동작을 검증한 결과가 아니다.

전체 원본에 미지원 분기가 있어도, 이미 형식을 확인한 함수 그룹을 **읽기 전용으로 추출**해 템플릿으로 삼을 수 있다. 다음 함수는 고유한 결합 문자열과 위 스키마의19바이트 블록 접두부를 사용하며, 인자·핀까지 왕복 확인한다. 이 추출 성공은 원본 전체를 다시 쓸 수 있다는 뜻이 아니다.

```python
def extract_known_function(raw, combined, function_id):
    needle = mfc_string(combined)
    if raw.count(needle) != 1:
        raise ValueError("Function string is missing or ambiguous")
    start = raw.index(needle) - struct.calcsize("<BIIIHI")
    if start < 0:
        raise ValueError("Invalid function prefix")
    reader = LDReader(raw)
    reader.pos = start
    block = reader.object()
    pins = [reader.object(), reader.object()]
    expected_pins = [dict(marker=1, type=35, position=block["position"]),
                     dict(marker=2, type=36, position=block["position"])]
    if (block["marker"] != 0 or block["type"] != 34 or
            block["function_id"] != function_id or block["text"] != combined or
            len(block["children"]) != 3 or
            ",".join(child["text"] for child in block["children"]) != combined or pins != expected_pins):
        raise ValueError("Unexpected native function layout")
    if b"".join(ld_object(obj) for obj in [block, *pins]) != raw[start:reader.pos]:
        raise ValueError("Native function group roundtrip mismatch")
    return block, pins
```

### 직렬 렁의 배치 예

확인된 직렬 행에서는 접점 열이1·4·7…이고 코일은94였다. 출력 MOV/TON/TMR는88에서 시작해 자식이88·91·94에 배치됐다.

| 회로 | 배선 | 행 meta 예: 행0 |
| --- | --- | --- |
| 접점1개 → OUT/SET/RST | 시작4 → 끝91, 코일94 | `[0,0,39,94,94,1]` |
| 접점1개 → MOV/TON/TMR | 시작4 → 끝85, 블록88 | `[0,0,39,88,94,1]` |
| 등가 비교 → 코일 | 비교 시작1·자식1/4/7, 배선10→91, 코일94 | `[0,0,39,94,94,7]` |

직렬 접점이 늘면 마지막 접점 다음 열에서 배선을 시작하고 meta[5]를 마지막 접점 위치로 바꾼다. 앞의 세 meta 값 `[0,0,39]`의 의미를 완전히 해석한 것은 아니므로, 다른 프로파일의 빈 행에 무조건 덮어쓰지 않는다.

### 작성 예: 내부 접점 → MOV 한 렁을 실제 파일로 구성

아래 예는 컨테이너 문서의 코드와 이 문서의 코덱을 같은 Python 모듈에 둔 뒤 실행한다. `template`은 **대상 CPU와 호환됨을 확인한 정상 프로젝트**, `output`은 새 파일 경로다. 이 예는 ProgramData가 정확히 하나인 일반 요소로 저장된 경우로 제한한다. 여러 프로그램이나 CDATA를 처리하는 일반 작성기로 확대하지 않는다.

```python
import base64
import bz2
from pathlib import Path
import re
import xml.etree.ElementTree as ET


def write_internal_mov_example(template, output):
    original = Path(template).read_bytes()
    xml, _ = read_xgwx(original)
    root = ET.fromstring(xml)
    payloads = root.findall(".//{*}ProgramData")
    if len(payloads) != 1:
        raise ValueError("Example requires exactly one ProgramData")
    pd = payloads[0]
    if pd.get("Version") != "LD VER 1.1" or pd.get("Compressed") != "1":
        raise ValueError("Unsupported ProgramData")
    original_bzip = base64.b64decode("".join((pd.text or "").split()), validate=True)
    raw = bz2.decompress(original_bzip)
    if ld_encode(ld_decode(raw)) != raw:
        raise ValueError("Native LD roundtrip failed")
    contact = dict(marker=255, type=6, position=1, flags=1, reserved=0, text="M00010")
    wire = dict(marker=255, type=2, position=4, flags=0, reserved=0, end=85)
    mov = dict(marker=0, type=34, position=88, flags=0x200001, reserved=0,
               function_id=148, text="MOV,123,D02000", children=[
                   dict(position=88, flags=0x200001, reserved=0, text="MOV"),
                   dict(position=91, flags=0x200000, reserved=0, text="123"),
                   dict(position=94, flags=0x200000, reserved=0, text="D02000")])
    pins = [dict(marker=1, type=35, position=88), dict(marker=2, type=36, position=88)]
    row = dict(id=0, marker=255, type=67, meta=[0,0,39,88,94,1], objects=[contact, wire, mov, *pins])
    ladder = dict(flags=0, height=1, networks=[dict(id=0, unknown=0, rows=[row])])
    new_raw = ld_encode(ladder)
    if ld_encode(ld_decode(new_raw)) != new_raw:
        raise ValueError("Generated LD roundtrip failed")
    new_payload = base64.b64encode(bz2.compress(new_raw))
    pattern = rb"<(?:[A-Za-z_][\w.-]*:)?ProgramData\b[^>]*>(.*?)</(?:[A-Za-z_][\w.-]*:)?ProgramData\s*>"
    matches = list(re.finditer(pattern, xml, re.S))
    if len(matches) != 1:
        raise ValueError("Example requires one lexical ProgramData element")
    span = matches[0]
    lexical_bzip = base64.b64decode(b"".join(span[1].split()), validate=True)
    if lexical_bzip != original_bzip:
        raise ValueError("Lexical and parsed ProgramData disagree")
    new_xml = xml[:span.start(1)] + new_payload + xml[span.end(1):]
    candidate = replace_xgwx_xml(original, new_xml)
    with Path(output).open("xb") as stream:
        stream.write(candidate)
```

이 예제는 내부 메모리 회로를 담는 **정적 후보 파일**을 작성한다. 하드웨어 파라미터·변수 목록·인덱스는 템플릿에서 남는다. 함수가 반환했다는 이유로 XG5000 열기·검사·저장 후 재열기까지 성공했다고 보고하지 않는다. 디렉터리 생성과 대상 CPU의 D02000/M00010 사용 가능 여부는 호출자가 확인한다.

ElementTree는 요소 텍스트의 CRLF를 LF로 정규화할 수 있다. 따라서 `pd.text.encode()`를 원본 XML에서 그대로 찾는 방법은 정상 샘플에서도 실패한다. 위 코드는 원문 요소의 내용 구간을 잡고 Base64를 해제한 값이 선택한 요소와 같은지 확인한 뒤 그 구간만 바꾼다. XML 전체의 줄바꿈을 바꾸지 않는다.

### 직렬화 예제가 없는 컴포넌트

병렬 접점·병렬 출력·분기 정의와 참조, 상승/하강 에지, 카운터, 산술, 32비트/실수 명령, 인덱스 주소, 사용자 FB, 설명문은 위 좁은 코덱의 지원 범위가 아니다. 이들은 XG5000에서 저장한 최소 예제를 읽어 객체와 참조 규칙을 추가하거나 네이티브 편집기로 작성한다. 접점 목록이나 니모닉 문자열만 맞춘 것으로 연결과 실행 의미가 보존됐다고 판단하지 않는다.

