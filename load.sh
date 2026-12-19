set -euo pipefail

usage() {
  echo "用法: $0 IP:port/route 併發數 總請求次數 [-t timeout秒]" >&2
  echo "範例: $0 10.0.0.5:8080/api/health 20 500 -t 3" >&2
  exit 1
}

if [ $# -lt 3 ]; then
  usage
fi

TARGET="$1"
CONCURRENCY="$2"
TOTAL="$3"
shift 3

TIMEOUT=5
while getopts ":t:" opt; do
  case "$opt" in
    t) TIMEOUT="$OPTARG" ;;
    *) usage ;;
  esac
done

if ! [[ "$CONCURRENCY" =~ ^[0-9]+$ ]] || ! [[ "$TOTAL" =~ ^[0-9]+$ ]]; then
  echo "併發數與總請求次數必須是正整數" >&2
  usage
fi

URL="http://${TARGET}"
TMPFILE=$(mktemp)
trap 'rm -f "$TMPFILE"' EXIT

echo "目標: $URL" >&2
echo "併發: $CONCURRENCY, 總請求: $TOTAL, timeout: ${TIMEOUT}s" >&2
echo "開始測試..." >&2

do_request() {
  local out ec
  out=$(curl -s -o /dev/null -w "%{http_code} %{time_total}" --max-time "$TIMEOUT" "$URL" 2>/dev/null)
  ec=$?
  if [ $ec -ne 0 ] || [ -z "$out" ]; then
    echo "000 ${TIMEOUT}"
  else
    echo "$out"
  fi
}
export -f do_request
export URL TIMEOUT

START=$(date +%s.%N)
seq 1 "$TOTAL" | xargs -P "$CONCURRENCY" -I{} bash -c do_request > "$TMPFILE"

END=$(date +%s.%N)
ELAPSED=$(awk -v s="$START" -v e="$END" 'BEGIN{d=e-s; if(d<=0)d=0.0001; printf "%.4f", d}')

TOTAL_DONE=$(wc -l < "$TMPFILE")
SUCCESS=$(awk '$1 ~ /^[23][0-9][0-9]$/' "$TMPFILE" | wc -l)
FAIL=$((TOTAL_DONE - SUCCESS))
AVGTIME=$(awk '$1 ~ /^[23][0-9][0-9]$/ {sum+=$2; n++} END {if(n>0) printf "%.4f", sum/n; else print "0"}' "$TMPFILE")
RPS=$(awk -v t="$TOTAL_DONE" -v el="$ELAPSED" 'BEGIN{printf "%.2f", t/el}')
LOSS_RATE=$(awk -v f="$FAIL" -v t="$TOTAL_DONE" 'BEGIN{if(t>0) printf "%.2f", f*100/t; else print "0"}')

echo "===================="
echo "總耗時        : ${ELAPSED}s"
echo "總請求數      : $TOTAL_DONE"
echo "成功(正常)    : $SUCCESS"
echo "失敗/遺失     : $FAIL (${LOSS_RATE}%)"
echo "速度          : ${RPS} req/s"
echo "平均回應時間  : ${AVGTIME}s (僅計成功請求)"
echo "狀態碼分佈    :"
awk '{print $1}' "$TMPFILE" | sort | uniq -c | sort -rn | sed 's/^/                /'


