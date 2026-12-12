"""Writes the benchmark's results as the comparison dashboard's data files: build/astrobench/dash/<name>.json,
each {rows, meta}, in Korean.

Inputs, under build/astrobench: res/summary.json (made by analyze.py from bench.py's runs), res/probe_tl (Deneb's
open sequence, from probe_open.py), and the judgements written below (C, F), made by eye from the side-by-side
captures in res/sheets on the run of 2026-12-12. After a new run, look at the sheets again and update C and F.
"""
import json
from pathlib import Path

WORK = Path(__file__).resolve().parents[2] / "build" / "astrobench"
OUT = WORK / "dash"
OUT.mkdir(parents=True, exist_ok=True)
CODE = Path(__file__).read_text(encoding="utf-8")
S = json.loads((WORK / "res" / "summary.json").read_text(encoding="utf-8"))
VIEWERS = {"deneb": "Deneb", "tenmon": "Tenmon", "astroviewer": "AstroViewer"}

OPEN = [  # case, label, what it is
    ("small", "light_001", "1200×800 u16"),
    ("mono26", "mono_001", "6248×4176 u16 (26 MP)"),
    ("osc26", "osc_001 (Bayer)", "6248×4176 u16 RGGB (26 MP)"),
    ("arp24", "Arp316 (Bayer, real)", "6016×4016 u16 (24 MP)"),
    ("u16_61", "u16_61mp", "9576×6388 u16 (61 MP)"),
    ("f32_61", "f32_61mp", "9576×6388 f32 (61 MP)"),
    ("rgbf32_61", "rgb_f32_61mp", "9576×6388×3 f32 (61 MP)"),
]
NOT_OPENED = {("astroviewer", "rgbf32_61"): "열지 못함: 시작 화면 그대로 (제목에 파일 이름 없음)"}
NOTES = {
    ("tenmon", "osc26"): "로드 후 툴바 버튼으로 디베이어를 켬 (+{c}초). Tenmon은 이 설정을 실행 사이에 기억하지 않음",
    ("tenmon", "arp24"): "로드 후 툴바 버튼으로 디베이어를 켬 (+{c}초)",
    ("astroviewer", "osc26"): "흑백으로 표시: FITS 디베이어 없음",
    ("astroviewer", "arp24"): "흑백으로 표시: FITS 디베이어 없음",
}


def write(name, rows, meta_extra):
    meta = [{"label": "export_dash.py", "value": CODE, "type": "code", "lang": "python"},
            {"label": "Input", "value": "res/summary.json, from bench.py runs on 2026-12-12 (analyze.py)"}] + meta_extra
    (OUT / f"{name}.json").write_text(json.dumps({"rows": rows, "meta": meta}, ensure_ascii=False, indent=1), encoding="utf-8")
    print(name, len(rows))


rows = []
for case, label, what in OPEN:
    for v, vn in VIEWERS.items():
        r = S[v][f"open_{case}"]
        opened = (v, case) not in NOT_OPENED
        note = NOT_OPENED.get((v, case)) or NOTES.get((v, case), "")
        if "{c}" in note:
            note = note.format(c=r.get("debayer_click_s"))
        rows.append({"case": case, "file": label, "frame": what, "viewer": vn,
                     "window_s": r["window_s"], "final_s": r["settled_s"] if opened else None,
                     "runs": len(r["runs"]), "peak_mb": r["peak_ws_mb"], "opened": "yes" if opened else "no", "note": note})
write("open", rows, [{"label": "Measure", "value": "5회(61 MP는 3회)의 중앙값. window_s: 창이 처음 보인 시각, final_s: 화면 영역이 2초간 변하지 않게 된 최종 화면이 처음 나타난 시각, peak_mb: 최대 작업 집합(MB)."}])

rows = []
for series, label in (("mono26", "흑백 26 MP"), ("osc26", "베이어 26 MP")):
    for v, vn in VIEWERS.items():
        r = S[v][f"nav_{series}"]
        rows.append({"series": label, "viewer": vn, "median_s": r["median_s"], "p95_s": r["p95_s"], "max_s": r["max_s"],
                     "steps": r["n"], "peak_mb": r["peak_ws_mb"]})
write("nav", rows, [{"label": "Measure", "value": "20개 파일을 한 번에 한 키씩 넘김. 키를 누른 때부터 화면이 멈출 때까지. AstroViewer는 명령줄로 연 뒤에는 다음 이미지가 동작하지 않아, 갤러리에서 2번 파일을 연 뒤 Ctrl+→로 18단계."}])

rows = []
EXPECT = 10
for test, label, gap in (("burst40_mono26", "흑백 26 MP, 40 ms 간격", 40), ("burst40_osc26", "베이어 26 MP, 40 ms 간격", 40), ("burst100_osc26", "베이어 26 MP, 100 ms 간격", 100)):
    for v, vn in VIEWERS.items():
        b = S[v][test]["bursts"]
        nxt = b[0]["title"].split(".")[0].split("_")[-1]
        start = 2 if v == "astroviewer" else 1
        landed = int(nxt)
        moved = landed - start
        ff = sorted(x["from_first_s"] for x in b)
        al = sorted(x["after_last_s"] for x in b)
        rows.append({"test": label, "viewer": vn, "gap_ms": gap, "presses": EXPECT, "moved": moved,
                     "exact": "yes" if moved == EXPECT and all(x["title"].split(".")[0].endswith(f"{start + EXPECT:03d}" if i % 2 == 0 else f"{start:03d}") for i, x in enumerate(b)) else "no",
                     "from_first_s": round((ff[1] + ff[2]) / 2, 3), "after_last_s": round((al[1] + al[2]) / 2, 3),
                     "peak_mb": S[v][test]["peak_ws_mb"]})
write("burst", rows, [{"label": "Measure", "value": "다음 키 10번을 일정 간격으로, 이어서 이전 키 10번, 두 차례. moved: 첫 연타로 이동한 장 수, exact: 네 번 모두 정확히 10장 이동. 시간은 4회 연타의 중앙값: 첫 키부터, 그리고 마지막 키 뒤 화면이 멈출 때까지."}])

rows = []
for f in sorted((WORK / "res" / "probe_tl").iterdir()):
    if not f.is_dir():
        continue
    ts = sorted(float(p.stem.split("_")[1]) for p in f.glob("*.png"))
    rows.append({"file": f.name, "first_s": ts[0], "final_s": ts[-1]})
write("deneb_first", rows, [{"label": "Measure", "value": "파일마다 probe_open.py 1회: 창 전체를 2초간 캡처. 그림이 처음 보인 시각과 마지막 변화(다듬어진 그림, 툴바와 상태 표시줄) 시각."}])

# Judged from the captures in res/sheets (shots_plain_*, shots_bayer_*) and Tenmon's runs on the files alone.
OK, WRONG, FAIL, NONE, CRASH = "ok", "wrong", "fail", "none", "crash"
C = [
    ("방향", "ROWORDER 없음 (FITS 기본: 첫 행이 아래)", OK, "", WRONG, "위아래 뒤집힘: 첫 행을 위에 그림", OK, ""),
    ("방향", "ROWORDER = TOP-DOWN", OK, "", OK, "", WRONG, "위아래 뒤집힘: ROWORDER 무시"),
    ("방향", "ROWORDER = BOTTOM-UP", OK, "", OK, "", OK, ""),
    ("값", "8비트", OK, "", OK, "", OK, "강한 스트레치로 계단 무늬"),
    ("값", "16비트 부호 있음", OK, "", WRONG, "배경이 하얗게 날아감", OK, ""),
    ("값", "16비트 BSCALE / BZERO, BLANK", OK, "", OK, "", OK, ""),
    ("값", "32비트 정수 (u32 BZERO, i32)", OK, "", FAIL, "흰 화면", OK, ""),
    ("값", "32/64비트 실수, 숫자가 아닌 값, 음수", OK, "", OK, "", OK, ""),
    ("구조", "RGB 3평면 (u16, f32)", OK, "", OK, "", OK, ""),
    ("구조", "7평면 큐브", OK, "1/7 페이지", CRASH, "열고 몇 초 뒤 접근 위반(0xC0000005)으로 종료, 파일 하나만 있는 폴더에서도", OK, ""),
    ("구조", "MEF: SCI, ERR, DQ 확장", OK, "1/4 페이지", OK, "1/4 페이지", FAIL, "열지 못함"),
    ("구조", "61 MP RGB 실수 (픽셀 735 MB)", OK, "", OK, "", FAIL, "열지 못함"),
    ("압축", ".fits.gz / .fit.gz (3개)", OK, "", WRONG, "같은 폴더의 다른 파일을 보여줌", FAIL, "열지 못함"),
    ("다른 형식", "XISF (u16, f32 RGB 평면, zlib)", NONE, "디코더 아직 없음", OK, "", OK, ""),
    ("다른 형식", "SER 동영상 (mono16, rgb8)", NONE, "디코더 아직 없음", FAIL, "검은 화면", OK, "프레임 재생기"),
    ("베이어", "BAYERPAT = RGGB", OK, "", OK, "", NONE, "흑백"),
    ("베이어", "BAYERPAT = BGGR, GBRG, GRBG", OK, "", WRONG, "늘 RGGB로 풀어 빨강·파랑 또는 초록·자홍이 뒤바뀜", NONE, "흑백"),
    ("베이어", "XBAYROFF / YBAYROFF와 ROWORDER (테스트 패턴 9개)", OK, "9개 모두 같은 색", WRONG, "오프셋 무시: 파일마다 색이 다름", NONE, "흑백"),
    ("베이어", "BAYERPAT이 틀린 실제 프레임 (Arp316)", OK, "자연스러운 색: 초록 대각선을 검사해 보정", WRONG, "보라색 캐스트", NONE, "흑백"),
    ("베이어", "화이트 밸런스 (센서 감도 R 0.62, G 1, B 0.78)", OK, "중립", NONE, "초록 기운: 화이트 밸런스 없음", NONE, "흑백"),
    ("베이어", "베이어 XISF", NONE, "XISF 디코더 아직 없음", OK, "", NONE, "흑백"),
    ("베이어", "베이어 SER", NONE, "SER 디코더 아직 없음", FAIL, "검은 화면", OK, "컬러"),
]
rows = [{"group": g, "case": c, "Deneb": d, "deneb_note": dn, "Tenmon": t, "tenmon_note": tn, "AstroViewer": a, "astroviewer_note": an}
        for g, c, d, dn, t, tn, a, an in C]
write("correct", rows, [{"label": "How judged", "value": "각 파일을 뷰어마다 기본 설정으로 열고, 나란히 놓은 캡처에서 합성 파일에 그려 넣은 TOP 글자와 R, G, B 패치를, 실제 프레임은 색을 확인. ok: 맞게 표시, wrong: 표시되지만 틀림, fail: 표시 못 함, crash: 뷰어가 종료됨, none: 지원 안 함."}])

F = [
    ("가격, 라이선스", "자체 개발", "무료, GPL-3", "무료 (Majinsoft)"),
    ("FITS", "지원: 모든 이미지 HDU와 큐브 평면을 페이지로", "지원", "지원"),
    ("gzip FITS (.fits.gz)", "지원", "미지원", "미지원"),
    ("XISF", "아직 없음 (계획)", "지원", "지원: zlib, LZ4, Zstandard"),
    ("SER 동영상", "아직 없음 (계획)", "미지원", "지원: 프레임 재생기"),
    ("일반 이미지 (JPEG, PNG, TIFF 등)", "지원: 범용 이미지 뷰어", "지원", "TIFF와 DNG만"),
    ("자동 스트레치", "STF, 고정 가능 (Shift+A)", "지원: 열 때 적용 옵션", "MTF와 Flatten (배경 기울기 제거)"),
    ("디베이어", "자동: BAYERPAT, 오프셋, 행 순서", "툴바 토글, 실행 사이에 기억 안 함", "없음 (DNG만)"),
    ("FITS 헤더", "아직 없음 (계획)", "이미지 정보 패널 (통계 포함)", "보기와 편집, 저장"),
    ("하늘 좌표, 별 이름", "없음", "플레이트 솔빙", "플레이트 솔루션으로 별과 별자리 이름"),
    ("한밤 촬영분 고르기", "이동/복사 (F7/F8), 별점 (Ctrl+1–5), 삭제", "마크", "갤러리 다중 선택과 삭제"),
    ("FITS 탐색기 썸네일", "없음", "없음", "지원: 스트레치와 Flatten 적용"),
]
rows = [{"feature": f, "Deneb": d, "Tenmon": t, "AstroViewer": a} for f, d, t, a in F]
write("features", rows, [{"label": "Sources", "value": "Deneb 문서 (docs/formats.md, docs/keys.md), 실행해 본 Tenmon 20261023 릴리스, 실행해 본 AstroViewer 1.0.79와 그 설명서 (Help > User Manual)."}])
