#!/bin/sh

set -eu

BOARD_IP="${1:-172.32.0.93}"
REMOTE_DIR="/opt/luckfox-ai-security"
REMOTE_USER="${REMOTE_USER:-root}"

BIN="app/build-rv1106/security-terminal"
CONFIG="config/app/security-terminal.ini"
MODEL="models/rknn/security_detect.rknn"
LABELS="models/labels/security_labels.txt"
TEST_IMAGE="test_images/raw/test.jpg"
RKNN_LIB="third_party/rknn/lib/librknnmrt.so"
JPEG_LIB="${JPEG_LIB:-/home/e1525/luckfox-pico/project/app/component/third_libs/lib/arm-rockchip830-linux-uclibcgnueabihf/libjpeg.so.9}"
ROCKIT_LIB="third_party/rockit/lib/librockit.so"
RGA_LIB="third_party/rockit/lib/librga.so"
MPP_LIB="third_party/mpp/lib/librockchip_mpp.so"
RKAIQ_LIB="${RKAIQ_LIB:-/home/e1525/luckfox-pico/media/isp/release_camera_engine_rkaiq_rv1106_arm-rockchip830-linux-uclibcgnueabihf/lib/librkaiq.so}"
RKAIQ_IQ_DIR="${RKAIQ_IQ_DIR:-/home/e1525/luckfox-pico/media/isp/release_camera_engine_rkaiq_rv1106_arm-rockchip830-linux-uclibcgnueabihf/isp_iqfiles}"

for required in "$BIN" "$CONFIG" "$MODEL" "$LABELS"; do
    if [ ! -f "$required" ]; then
        echo "missing required file: $required" >&2
        exit 1
    fi
done

# SSH 多路复用：建立一条常驻连接，后续 scp/ssh 全部复用，只输一次密码。
CTRL_SOCKET="/tmp/luckfox-deploy-$$"
TARGET="$REMOTE_USER@$BOARD_IP"

cleanup() {
    ssh -S "$CTRL_SOCKET" -O exit "$TARGET" 2>/dev/null || true
    rm -f "$CTRL_SOCKET"
}
trap cleanup EXIT

echo "connecting to $TARGET (password once) ..."
ssh -M -S "$CTRL_SOCKET" -Nf "$TARGET"

scp_opts="-o ControlPath=$CTRL_SOCKET"

echo "Deploy target: $TARGET:$REMOTE_DIR"
ssh $scp_opts "$TARGET" "mkdir -p '$REMOTE_DIR/bin' '$REMOTE_DIR/config' '$REMOTE_DIR/models' '$REMOTE_DIR/test_images' '$REMOTE_DIR/logs/events' '$REMOTE_DIR/lib'"

scp $scp_opts "$BIN"    "$TARGET:$REMOTE_DIR/bin/security-terminal.real"
scp $scp_opts "$CONFIG" "$TARGET:$REMOTE_DIR/config/security-terminal.ini"
scp $scp_opts "$MODEL"  "$TARGET:$REMOTE_DIR/models/security_detect.rknn"
scp $scp_opts "$LABELS" "$TARGET:$REMOTE_DIR/models/security_labels.txt"

if [ -f "$TEST_IMAGE" ]; then
    scp $scp_opts "$TEST_IMAGE" "$TARGET:$REMOTE_DIR/test_images/test.jpg"
fi

if [ -f "$RKNN_LIB" ]; then
    scp $scp_opts "$RKNN_LIB" "$TARGET:$REMOTE_DIR/lib/librknnmrt.so"
fi

if [ -f "$JPEG_LIB" ]; then
    scp $scp_opts "$JPEG_LIB" "$TARGET:$REMOTE_DIR/lib/libjpeg.so.9"
fi

if [ -f "$ROCKIT_LIB" ]; then
    scp $scp_opts "$ROCKIT_LIB" "$TARGET:$REMOTE_DIR/lib/librockit.so"
fi

if [ -f "$RGA_LIB" ]; then
    scp $scp_opts "$RGA_LIB" "$TARGET:$REMOTE_DIR/lib/librga.so"
fi

if [ -f "$MPP_LIB" ]; then
    scp $scp_opts "$MPP_LIB" "$TARGET:$REMOTE_DIR/lib/librockchip_mpp.so"
    scp $scp_opts "$MPP_LIB" "$TARGET:$REMOTE_DIR/lib/librockchip_mpp.so.1"
fi

if [ -f "$RKAIQ_LIB" ]; then
    scp $scp_opts "$RKAIQ_LIB" "$TARGET:$REMOTE_DIR/lib/librkaiq.so"
fi

if [ -d "$RKAIQ_IQ_DIR" ]; then
    ssh $scp_opts "$TARGET" "mkdir -p /etc/iqfiles"
    scp $scp_opts -r "$RKAIQ_IQ_DIR"/* "$TARGET:/etc/iqfiles/"
fi

ssh $scp_opts "$TARGET" "cat > '$REMOTE_DIR/bin/security-terminal' <<'EOF'
#!/bin/sh
APP_DIR=/opt/luckfox-ai-security
export LD_LIBRARY_PATH=\"\$APP_DIR/lib:\${LD_LIBRARY_PATH:-}\"
exec \"\$APP_DIR/bin/security-terminal.real\" \"\$@\"
EOF
chmod +x '$REMOTE_DIR/bin/security-terminal' '$REMOTE_DIR/bin/security-terminal.real'
chmod 644 '$REMOTE_DIR/lib'/*.so* 2>/dev/null || true"

echo "Remote file check:"
ssh $scp_opts "$TARGET" "ls -l '$REMOTE_DIR/bin/security-terminal' '$REMOTE_DIR/bin/security-terminal.real' '$REMOTE_DIR/models/security_detect.rknn'; command -v sha256sum >/dev/null 2>&1 && sha256sum '$REMOTE_DIR/bin/security-terminal.real' '$REMOTE_DIR/models/security_detect.rknn' || true"

echo "Deploy complete."
echo "Manual test command on board:"
echo "  $REMOTE_DIR/bin/security-terminal $REMOTE_DIR/config/security-terminal.ini"
