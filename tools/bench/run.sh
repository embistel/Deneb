#!/bin/bash
# The astro viewer benchmark (tools/bench/README.md). Git Bash, from anywhere:
#
#   bash tools/bench/run.sh prepare                     the series, the 61 MP frames, the real Bayer frame
#   bash tools/bench/run.sh <viewer> [part ...]         viewer: deneb, tenmon, astroviewer
#                                                       part: open nav burst shots (all four by default)
#   bash tools/bench/run.sh probe [viewer]              the open sequence of the open files (default deneb)
#
# Results in build/astrobench/res/<viewer>/ (log.txt, *.json, shots_*/*.png). PYTHON picks the interpreter.
# Leave the PC alone while it runs (about 25 min for one viewer, all parts), and run it in the foreground.
set -u
B=$(cd "$(dirname "$0")" && pwd -W)
ROOT=$(cd "$B/../.." && pwd -W)
W=$ROOT/build/astrobench
S=$ROOT/samples/astro
PY="${PYTHON:-python}"
BENCH="$PY $B/bench.py"

OPEN_FILES=("$S/synth/subs/light_001.fits" "$W/series_mono/mono_001.fits" "$W/series_osc/osc_001.fits"
            "$W/data/Arp316_CFA_00001.fit" "$W/big/u16_61mp.fits" "$W/big/f32_61mp.fits" "$W/big/rgb_f32_61mp.fits")

need() {
  for f in "$@"; do
    [ -e "$f" ] || { echo "missing: $f (bash tools/bench/run.sh prepare)" >&2; exit 1; }
  done
}

if [ "${1:-}" = prepare ]; then
  [ -e "$S/synth/subs/light_001.fits" ] || { echo "no synthetic set: python tools/make_astroset.py" >&2; exit 1; }
  [ -e "$S/real/arp316-bayer/Arp316_Session1_CFA_00001.fit.gz" ] || { echo "no real set: python tools/fetch_astroset.py" >&2; exit 1; }
  mkdir -p "$W/data"
  [ -e "$W/series_mono/mono_020.fits" ] || $PY "$B/make_series.py" "$W/series_mono" mono
  [ -e "$W/series_osc/osc_020.fits" ] || $PY "$B/make_series.py" "$W/series_osc" osc
  [ -e "$W/big/rgb_f32_61mp.fits" ] || $PY "$B/make_big.py" "$W/big"
  # The real OSC frame, out of its .gz: Tenmon and AstroViewer do not open gzip FITS.
  [ -e "$W/data/Arp316_CFA_00001.fit" ] || gzip -dc "$S/real/arp316-bayer/Arp316_Session1_CFA_00001.fit.gz" > "$W/data/Arp316_CFA_00001.fit"
  echo "ready in $W"
  exit 0
fi

if [ "${1:-}" = probe ]; then
  V=${2:-deneb}
  need "${OPEN_FILES[@]}"
  for f in "${OPEN_FILES[@]}"; do
    echo "== $(basename "$f")"
    $PY "$B/probe_open.py" "$V" "$f"
  done
  exit 0
fi

USAGE="usage: run.sh prepare | run.sh <deneb|tenmon|astroviewer> [open nav burst shots] | run.sh probe [viewer]"
V=${1:-}
case $V in deneb|tenmon|astroviewer) ;; *) echo "$USAGE" >&2; exit 1 ;; esac
shift
PARTS=${*:-open nav burst shots}
for part in $PARTS; do
  case $part in open|nav|burst|shots) ;; *) echo "unknown part: $part (open nav burst shots)" >&2; exit 1 ;; esac
done
R=$W/res/$V
mkdir -p "$R"
log() { echo "[$(date +%T)] $*" | tee -a "$R/log.txt"; }
# AstroViewer's steps start from file 2 (see astroviewer_select in bench.py): 18 steps to the last of 20.
STEPS=19; [ "$V" = astroviewer ] && STEPS=18

for part in $PARTS; do
  case $part in
  open)
    need "${OPEN_FILES[@]}"
    log open
    $BENCH open "$V" "$R/open_small.json"     "${OPEN_FILES[0]}" 5          >> "$R/log.txt" 2>&1
    $BENCH open "$V" "$R/open_mono26.json"    "${OPEN_FILES[1]}" 5          >> "$R/log.txt" 2>&1
    $BENCH open "$V" "$R/open_osc26.json"     "${OPEN_FILES[2]}" 5 --bayer  >> "$R/log.txt" 2>&1
    $BENCH open "$V" "$R/open_arp24.json"     "${OPEN_FILES[3]}" 5 --bayer  >> "$R/log.txt" 2>&1
    $BENCH open "$V" "$R/open_u16_61.json"    "${OPEN_FILES[4]}" 3          >> "$R/log.txt" 2>&1
    $BENCH open "$V" "$R/open_f32_61.json"    "${OPEN_FILES[5]}" 3          >> "$R/log.txt" 2>&1
    $BENCH open "$V" "$R/open_rgbf32_61.json" "${OPEN_FILES[6]}" 3          >> "$R/log.txt" 2>&1
    ;;
  nav)
    need "$W/series_mono/mono_001.fits" "$W/series_osc/osc_001.fits"
    log nav
    $BENCH nav "$V" "$R/nav_mono26.json" "$W/series_mono/mono_001.fits" $STEPS          >> "$R/log.txt" 2>&1
    $BENCH nav "$V" "$R/nav_osc26.json"  "$W/series_osc/osc_001.fits" $STEPS --bayer    >> "$R/log.txt" 2>&1
    ;;
  burst)
    need "$W/series_mono/mono_001.fits" "$W/series_osc/osc_001.fits"
    log burst
    $BENCH burst "$V" "$R/burst40_mono26.json"  "$W/series_mono/mono_001.fits" 10 0.04         >> "$R/log.txt" 2>&1
    $BENCH burst "$V" "$R/burst40_osc26.json"   "$W/series_osc/osc_001.fits" 10 0.04 --bayer   >> "$R/log.txt" 2>&1
    $BENCH burst "$V" "$R/burst100_osc26.json"  "$W/series_osc/osc_001.fits" 10 0.1 --bayer    >> "$R/log.txt" 2>&1
    ;;
  shots)
    F=$S/synth/fits
    need "$F/u8.fits" "$W/data/Arp316_CFA_00001.fit"
    log shots
    $BENCH shot "$V" "$R/shots_plain" $F/u8.fits $F/i16_signed.fits $F/i16_blank.fits $F/i16_bscale_bzero.fits $F/u16_bzero.fits \
      $F/u16_bzero.fits.gz $F/u16_roworder_bottomup.fits $F/u16_roworder_topdown.fits $F/u16_topdown_no_roworder.fits \
      $F/u32_bzero.fits $F/i32.fits $F/f32_norm.fits $F/f32_adu.fits $F/f32_nan.fits $F/f32_negative.fits $F/f64.fits \
      $F/rgb_u16.fits $F/rgb_f32.fits $F/cube_f32_7.fits $F/mef_sci_err_dq.fits $F/header_long.fits \
      $S/synth/xisf/u16_gray.xisf $S/synth/xisf/f32_rgb_planar.xisf $S/synth/xisf/u16_gray_zlib.xisf \
      $S/synth/ser/mono16_le_flag0.ser $S/synth/ser/rgb8.ser \
      $S/real/astropy/HorseHead.fits $S/real/astropy/herschel-350.fits.gz                  >> "$R/log.txt" 2>&1
    HK="$S/real/bayer-test-pattern/bayer_test_pattern v6"
    $BENCH shot "$V" "$R/shots_bayer" --bayer $F/cfa_RGGB.fits $F/cfa_GRBG.fits $F/cfa_GBRG.fits $F/cfa_BGGR.fits \
      $F/cfa_RGGB_bottomup.fits $F/cfa_GRBG_bottomup_odd.fits $F/cfa_RGGB_f32.fits $F/cfa_no_bayerpat.fits \
      "$HK/bayer_test_pattern v6.fits" "$HK/bayer_test_pattern v6, roworder is top-down.fits" "$HK/bayer_test_pattern v6, roworder is bottom-up.fits" \
      "$HK/bayer_test_pattern v6,  roworder is top-down, xbayroff=1, ybayroff=0.fits" "$HK/bayer_test_pattern v6,  roworder is top-down, xbayroff=0, ybayroff=1.fits" \
      "$HK/bayer_test_pattern v6,  roworder is top-down, xbayroff=1, ybayroff=1.fits" "$HK/bayer_test_pattern v6,  roworder is bottom-up, xbayroff=1, ybayroff=0.fits" \
      "$HK/bayer_test_pattern v6,  roworder is bottom-up, xbayroff=0, ybayroff=1.fits" "$HK/bayer_test_pattern v6,  roworder is bottom-up, xbayroff=1, ybayroff=1.fits" \
      "$W/data/Arp316_CFA_00001.fit" $S/real/arp316-bayer/Arp316_Session1_CFA_00001.fit.gz \
      $S/synth/xisf/u16_cfa_RGGB.xisf $S/synth/ser/bayer_RGGB8.ser                            >> "$R/log.txt" 2>&1
    ;;
  *) echo "unknown part: $part (open nav burst shots)" >&2; exit 1 ;;
  esac
done
log done
