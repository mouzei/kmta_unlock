#!/system/bin/sh
# 在第三方Recovery里通过 adb shell 执行:
#   sh /tmp/kmtaunlock/kmtaunlock.sh probe      # 只读探测（默认）
#   sh /tmp/kmtaunlock/kmtaunlock.sh unlock     # 解锁: unlock=1, unlock_critical=1，并再次探测检查结果
#   sh /tmp/kmtaunlock/kmtaunlock.sh lock       # 上锁: unlock=0, unlock_critical=0，并再次探测检查结果
DIR=/tmp/kmtaunlock
MODE="${1:-probe}"
BIN="$DIR/kmtaunlock"

export PATH="/sbin:/system/bin:/system/xbin:/vendor/bin"
# kmtaunlock 通过 dlopen 加载设备自带的 /vendor/lib64/libQSEEComAPI.so（依赖库也从 /vendor/lib64 解析）
export LD_LIBRARY_PATH="/vendor/lib64:/vendor/lib64/hw:/system/lib64:/vendor/lib:/system/lib:$DIR"

chmod 755 "$BIN" 2>/dev/null

echo "=== 环境检查 ==="
echo "id: $(id 2>&1)"
echo "kernel: $(uname -r 2>&1)"
echo "selinux: $(getenforce 2>&1)"
echo "recovery: $(ls /sbin/recovery 2>&1)"
echo "qseecomd: $(ps -A 2>&1 | grep -i qseecomd | grep -v grep)"
echo "--- 设备节点 ---"
ls -l /dev/qseecom /dev/smcinvoke /dev/dma_heap/qcom,qseecom /dev/dma_heap/qcom,qseecom-ta 2>&1
echo "--- vendor 库 ---"
ls -l /vendor/lib64/libQSEEComAPI.so 2>&1

if ! ps -A 2>/dev/null | grep -i qseecomd | grep -v grep >/dev/null 2>&1; then
  echo "qseecomd 未运行，尝试手动启动..."
  /vendor/bin/qseecomd > /dev/qseecomd.log 2>&1 &
  sleep 3
fi

echo "=== 只读探测 ==="
"$BIN" probe
PROBE_RC=$?
echo "probe rc=$PROBE_RC"

if [ "$MODE" = "unlock" ]; then
  echo "=== 开始解锁BL ==="
  "$BIN" unlock
  echo "unlock rc=$?"

  echo "=== 检查结果 ==="
  "$BIN" probe > "$DIR/probe.log" 2>&1
  cat "$DIR/probe.log"
  if grep -q "unlock=1" "$DIR/probe.log"; then
    echo "BL解锁成功"
    echo "Bootloader unlocked successfully."
  else
    echo "BL解锁失败。请查看日志"
    echo "Bootloader unlock failed. Please check the log."
  fi
fi

if [ "$MODE" = "lock" ]; then
  echo "=== 开始上锁BL ==="
  "$BIN" lock
  echo "lock rc=$?"

  echo "=== 检查结果 ==="
  "$BIN" probe > "$DIR/probe.log" 2>&1
  cat "$DIR/probe.log"
  if grep -q "unlock=0" "$DIR/probe.log"; then
    echo "BL上锁成功"
    echo "Bootloader locked successfully."
  else
    echo "BL上锁失败。请查看日志"
    echo "Bootloader lock failed. Please check the log."
  fi
fi
