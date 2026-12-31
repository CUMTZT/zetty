#!/usr/bin/env bash
set -euo pipefail

VERSION=""
BASE_URL="${ZERMINAL_UPDATE_BASE_URL:-http://47.94.215.223:18080/zerminal}"
NOTES=""
NOTES_SET=0
KEY_PATH="${ZERMINAL_UPDATE_SIGNING_KEY:-$HOME/.config/zerminal-release/update_signing_ed25519.pem}"
PUB_PATH="${ZERMINAL_UPDATE_SIGNING_PUB:-$HOME/.config/zerminal-release/update_signing_ed25519.pub.pem}"
REMOTE="${ZERMINAL_UPDATE_REMOTE:-root@47.94.215.223}"
REMOTE_PORT="${ZERMINAL_UPDATE_PORT:-12022}"
REMOTE_DIR="${ZERMINAL_UPDATE_DIR:-/var/www/zerminal-updates}"
FROM_DIR=""
OUT_DIR=""
MERGE_MANIFEST=""
MERGE_REMOTE=0
UPLOAD=1
INIT_KEY=0
ARTIFACTS=()

usage() {
    cat <<'EOF'
Usage: scripts/publish-update.sh [options]

Options:
  --init-key               Generate Ed25519 signing keypair if missing (never uploaded)
  --version <ver>          Release version (e.g. 0.1.0; default: CMakeLists.txt version)
  --base-url <url>         Public base URL (default: http://47.94.215.223:18080/zerminal)
  --notes <text>           Release notes written to latest.json
  --from-dir <dir>         Auto-discover .deb/.dmg/.msi artifacts in <dir>
  --artifact <k=path>      Explicit platform artifact (repeatable), e.g.:
                           linux-amd64-deb=/path/to/zerminal_0.1.0_amd64.deb
                           windows-x64-msi=/path/to/Zerminal-0.1.0-x64.msi
  --merge-manifest <file>  Preserve same-version platforms/notes from a local latest.json
  --merge-remote           Fetch remote latest.json and preserve same-version platforms/notes
  --key <path>             Ed25519 private key path
  --pub <path>             Ed25519 public key output path
  --remote <user@host>     SSH destination (default: root@47.94.215.223)
  --port <port>            SSH port (default: 12022)
  --remote-dir <dir>       Remote web root (default: /var/www/zerminal-updates)
  --out-dir <dir>          Local output directory for latest.json & .sig
  --no-upload              Only generate and sign manifest locally
  -h, --help               Show this help message
EOF
}

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

while [ $# -gt 0 ]; do
    case "$1" in
    --init-key) INIT_KEY=1; shift ;;
    --version) VERSION="${2:?missing value for --version}"; shift 2 ;;
    --base-url) BASE_URL="${2:?missing value for --base-url}"; shift 2 ;;
    --notes) NOTES="${2:?missing value for --notes}"; NOTES_SET=1; shift 2 ;;
    --from-dir) FROM_DIR="${2:?missing value for --from-dir}"; shift 2 ;;
    --artifact) ARTIFACTS+=("${2:?missing value for --artifact}"); shift 2 ;;
    --merge-manifest) MERGE_MANIFEST="${2:?missing value for --merge-manifest}"; shift 2 ;;
    --merge-remote) MERGE_REMOTE=1; shift ;;
    --key) KEY_PATH="${2:?missing value for --key}"; shift 2 ;;
    --pub) PUB_PATH="${2:?missing value for --pub}"; shift 2 ;;
    --remote) REMOTE="${2:?missing value for --remote}"; shift 2 ;;
    --port) REMOTE_PORT="${2:?missing value for --port}"; shift 2 ;;
    --remote-dir) REMOTE_DIR="${2:?missing value for --remote-dir}"; shift 2 ;;
    --out-dir) OUT_DIR="${2:?missing value for --out-dir}"; shift 2 ;;
    --no-upload) UPLOAD=0; shift ;;
    -h|--help) usage; exit 0 ;;
    *) echo "Unknown option: $1" >&2; usage >&2; exit 1 ;;
    esac
done

ensure_keypair() {
    if [ ! -f "$KEY_PATH" ]; then
        if [ "$INIT_KEY" -ne 1 ]; then
            echo "Signing key not found: $KEY_PATH (pass --init-key to generate one)." >&2
            exit 1
        fi
        mkdir -p "$(dirname "$KEY_PATH")" "$(dirname "$PUB_PATH")"
        umask 0077
        openssl genpkey -algorithm ED25519 -out "$KEY_PATH"
        chmod 0600 "$KEY_PATH"
        openssl pkey -in "$KEY_PATH" -pubout -out "$PUB_PATH"
        chmod 0644 "$PUB_PATH"
        echo "==> Generated Ed25519 signing keypair:"
        echo "    private (KEEP SECRET, back up offline): $KEY_PATH"
        echo "    public  (embed in Zerminal client)    : $PUB_PATH"
    elif [ ! -f "$PUB_PATH" ]; then
        mkdir -p "$(dirname "$PUB_PATH")"
        openssl pkey -in "$KEY_PATH" -pubout -out "$PUB_PATH"
        chmod 0644 "$PUB_PATH"
    fi
}

ensure_keypair

if [ -z "$FROM_DIR" ] && [ "${#ARTIFACTS[@]}" -eq 0 ] && [ "$INIT_KEY" -eq 1 ]; then
    exit 0
fi

if [ -z "$VERSION" ]; then
    VERSION="$(sed -nE 's/^project\([[:space:]]*zerminal[[:space:]]+VERSION[[:space:]]+([0-9]+(\.[0-9]+)+).*/\1/p' "$ROOT/CMakeLists.txt" | head -1)"
fi
if [ -z "$VERSION" ] || ! [[ "$VERSION" =~ ^[0-9]+(\.[0-9]+){1,3}(-[A-Za-z0-9.+~]+)?$ ]]; then
    echo "Invalid version '$VERSION'." >&2
    exit 1
fi

BASE_URL="${BASE_URL%/}"
if [ -z "$OUT_DIR" ]; then
    OUT_DIR="$(mktemp -d "${TMPDIR:-/tmp}/zerminal-publish.XXXXXX")"
    trap 'rm -rf "$OUT_DIR"' EXIT
else
    mkdir -p "$OUT_DIR"
fi

if [ -n "$MERGE_MANIFEST" ] && [ "$MERGE_REMOTE" -eq 1 ]; then
    echo "Use only one of --merge-manifest or --merge-remote." >&2
    exit 1
fi
if [ -n "$MERGE_MANIFEST" ] && [ ! -f "$MERGE_MANIFEST" ]; then
    echo "Merge manifest not found: $MERGE_MANIFEST" >&2
    exit 1
fi

ssh_opts=(-o BatchMode=yes -p "$REMOTE_PORT")
scp_opts=(-o BatchMode=yes -P "$REMOTE_PORT")

if [ "$MERGE_REMOTE" -eq 1 ]; then
    fetched_manifest="$OUT_DIR/.existing-latest.json"
    if ssh "${ssh_opts[@]}" "$REMOTE" "test -f '$REMOTE_DIR/latest.json' && cat '$REMOTE_DIR/latest.json'" > "$fetched_manifest"; then
        if [ -s "$fetched_manifest" ]; then
            MERGE_MANIFEST="$fetched_manifest"
        fi
    else
        echo "==> No existing remote latest.json fetched; starting fresh manifest" >&2
        rm -f "$fetched_manifest"
    fi
fi

# Collect artifacts either explicitly or from --from-dir.
declare -A MAP=()
if [ -n "$FROM_DIR" ]; then
    [ -d "$FROM_DIR" ] || { echo "Artifact dir not found: $FROM_DIR" >&2; exit 1; }
    for f in "$FROM_DIR"/zerminal_*_amd64.deb; do [ -f "$f" ] && MAP["linux-amd64-deb"]="$f"; done
    for f in "$FROM_DIR"/zerminal_*_arm64.deb; do [ -f "$f" ] && MAP["linux-arm64-deb"]="$f"; done
    for f in "$FROM_DIR"/Zerminal-*-macos-arm64.dmg; do [ -f "$f" ] && MAP["macos-arm64-dmg"]="$f"; done
    for f in "$FROM_DIR"/Zerminal-*-macos-x86_64.dmg; do [ -f "$f" ] && MAP["macos-x86_64-dmg"]="$f"; done
    for f in "$FROM_DIR"/Zerminal-*-x64.msi; do [ -f "$f" ] && MAP["windows-x64-msi"]="$f"; done
fi
for entry in "${ARTIFACTS[@]}"; do
    key="${entry%%=*}"
    path="${entry#*=}"
    [ -n "$key" ] && [ -f "$path" ] || { echo "Invalid artifact spec: $entry" >&2; exit 1; }
    MAP["$key"]="$path"
done

if [ "${#MAP[@]}" -eq 0 ]; then
    echo "No artifacts supplied. Use --from-dir or --artifact <platform=path>." >&2
    exit 1
fi

manifest="$OUT_DIR/latest.json"
sig="$OUT_DIR/latest.json.sig"
sums="$OUT_DIR/SHA256SUMS.txt"
: > "$sums"

# Build latest.json safely via python3 (handles JSON escaping cleanly).
python3 - "$VERSION" "$BASE_URL" "$NOTES" "$NOTES_SET" "$MERGE_MANIFEST" "$manifest" "$sums" "${!MAP[@]}" -- "${MAP[@]}" <<'PY'
import datetime, hashlib, json, os, sys

version = sys.argv[1]
base_url = sys.argv[2].rstrip("/")
notes = sys.argv[3]
notes_set = sys.argv[4] == "1"
merge_path = sys.argv[5]
manifest_path = sys.argv[6]
sums_path = sys.argv[7]
rest = sys.argv[8:]
sep = rest.index("--")
keys = rest[:sep]
vals = rest[sep + 1:]

platforms = {}
merged_notes = notes
if merge_path:
    with open(merge_path, "r", encoding="utf-8") as f:
        existing = json.load(f)
    if str(existing.get("version", "")).strip() == version:
        old_platforms = existing.get("platforms", {})
        if isinstance(old_platforms, dict):
            platforms.update(old_platforms)
        if not notes_set and isinstance(existing.get("notes"), str):
            merged_notes = existing["notes"]
        print(
            f"==> Merged {len(platforms)} existing platform(s) from {version} manifest",
            file=sys.stderr,
        )
    else:
        print(
            f"==> Ignoring existing manifest version '{existing.get('version', '')}' (publishing {version})",
            file=sys.stderr,
        )

for key, path in sorted(zip(keys, vals)):
    size = os.path.getsize(path)
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    digest = h.hexdigest()
    filename = os.path.basename(path)
    platforms[key] = {
        "file": filename,
        "url": f"{base_url}/releases/{version}/{filename}",
        "sha256": digest,
        "size": size,
    }

platforms = dict(sorted(platforms.items()))
sum_lines = []
for key, meta in platforms.items():
    if isinstance(meta, dict) and meta.get("sha256") and meta.get("file"):
        sum_lines.append(f"{meta['sha256']}  {meta['file']}\n")

doc = {
    "version": version,
    "releaseDate": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    "notes": merged_notes,
    "platforms": platforms,
}
with open(manifest_path, "w", encoding="utf-8") as f:
    json.dump(doc, f, ensure_ascii=False, indent=2)
    f.write("\n")
with open(sums_path, "w", encoding="utf-8") as f:
    f.writelines(sum_lines)
PY
rm -f "$OUT_DIR/.existing-latest.json"

ed25519_sign_verify() {
    local mode="$1" # sign | verify
    local key="$2"
    local input="$3"
    local sigfile="$4"
    if openssl pkeyutl -help 2>&1 | grep -q -- '-rawin'; then
        if [ "$mode" = "sign" ]; then
            openssl pkeyutl -sign -inkey "$key" -rawin -in "$input" -out "$sigfile"
        else
            openssl pkeyutl -verify -pubin -inkey "$key" -rawin -in "$input" -sigfile "$sigfile"
        fi
        return $?
    fi
    # OpenSSL <= 1.1.1f CLI lacks -rawin for Ed25519, though libcrypto supports
    # EVP_DigestSign/EVP_DigestVerify natively. Compile a tiny helper in a temp dir.
    local helper_dir
    helper_dir="$(mktemp -d "${TMPDIR:-/tmp}/zerminal-ed25519.XXXXXX")"
    cat > "$helper_dir/ed25519.c" <<'CEOF'
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned char *read_all(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    fseek(f, 0, SEEK_SET);
    unsigned char *buf = (unsigned char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (n != (size_t)sz) { free(buf); return NULL; }
    *out_len = n;
    return buf;
}

int main(int argc, char **argv) {
    if (argc != 5) return 2;
    int is_sign = strcmp(argv[1], "sign") == 0;
    size_t data_len = 0;
    unsigned char *data = read_all(argv[3], &data_len);
    if (!data) { fprintf(stderr, "failed to read input\n"); return 1; }
    FILE *kf = fopen(argv[2], "rb");
    if (!kf) { free(data); fprintf(stderr, "failed to open key\n"); return 1; }
    EVP_PKEY *pkey = is_sign ? PEM_read_PrivateKey(kf, NULL, NULL, NULL)
                             : PEM_read_PUBKEY(kf, NULL, NULL, NULL);
    fclose(kf);
    if (!pkey) { free(data); fprintf(stderr, "failed to load key\n"); return 1; }
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    int rc = 1;
    if (is_sign) {
        size_t sig_len = 0;
        if (EVP_DigestSignInit(ctx, NULL, NULL, NULL, pkey) == 1
            && EVP_DigestSign(ctx, NULL, &sig_len, data, data_len) == 1) {
            unsigned char *sig = (unsigned char *)malloc(sig_len);
            if (sig && EVP_DigestSign(ctx, sig, &sig_len, data, data_len) == 1) {
                FILE *sf = fopen(argv[4], "wb");
                if (sf && fwrite(sig, 1, sig_len, sf) == sig_len) rc = 0;
                if (sf) fclose(sf);
            }
            free(sig);
        }
    } else {
        size_t sig_len = 0;
        unsigned char *sig = read_all(argv[4], &sig_len);
        if (sig && EVP_DigestVerifyInit(ctx, NULL, NULL, NULL, pkey) == 1
            && EVP_DigestVerify(ctx, sig, sig_len, data, data_len) == 1) {
            rc = 0;
        }
        free(sig);
    }
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    free(data);
    return rc;
}
CEOF
    local rc=1
    local extra_cflags=()
    local extra_ldflags=()
    if [ -d "$ROOT/.deps/extra/usr/include/openssl" ]; then
        extra_cflags+=(-I"$ROOT/.deps/extra/usr/include")
    fi
    if [ -d "$ROOT/.deps/extra/usr/lib/x86_64-linux-gnu" ]; then
        extra_ldflags+=(-L"$ROOT/.deps/extra/usr/lib/x86_64-linux-gnu")
    fi
    if cc -O2 "${extra_cflags[@]}" "$helper_dir/ed25519.c" "${extra_ldflags[@]}" -lcrypto -o "$helper_dir/ed25519" 2>"$helper_dir/err"; then
        "$helper_dir/ed25519" "$mode" "$key" "$input" "$sigfile"
        rc=$?
    else
        cat "$helper_dir/err" >&2
    fi
    rm -rf "$helper_dir"
    return "$rc"
}

echo "==> Signing $manifest with Ed25519"
ed25519_sign_verify sign "$KEY_PATH" "$manifest" "$sig"
ed25519_sign_verify verify "$PUB_PATH" "$manifest" "$sig"
echo "==> Signature verified locally"
cat "$manifest"

if [ "$UPLOAD" -eq 0 ]; then
    echo "==> --no-upload specified; artifacts remain in $OUT_DIR"
    exit 0
fi

echo "==> Ensuring remote release directory exists"
ssh "${ssh_opts[@]}" "$REMOTE" "mkdir -p '$REMOTE_DIR/releases/$VERSION'"

# Upload release binaries BEFORE publishing latest.json so clients never see a broken manifest.
for key in "${!MAP[@]}"; do
    path="${MAP[$key]}"
    echo "==> Uploading $key: $(basename "$path")"
    scp "${scp_opts[@]}" "$path" "$REMOTE:$REMOTE_DIR/releases/$VERSION/"
done

echo "==> Uploading manifest atomically"
scp "${scp_opts[@]}" "$manifest" "$REMOTE:$REMOTE_DIR/.latest.json.new"
scp "${scp_opts[@]}" "$sig" "$REMOTE:$REMOTE_DIR/.latest.json.sig.new"
scp "${scp_opts[@]}" "$sums" "$REMOTE:$REMOTE_DIR/.SHA256SUMS.txt.new"
ssh "${ssh_opts[@]}" "$REMOTE" \
    "chmod 0644 '$REMOTE_DIR/.latest.json.new' '$REMOTE_DIR/.latest.json.sig.new' '$REMOTE_DIR/.SHA256SUMS.txt.new' '$REMOTE_DIR/releases/$VERSION/'* 2>/dev/null || true; \
     mv '$REMOTE_DIR/.latest.json.new' '$REMOTE_DIR/latest.json'; \
     mv '$REMOTE_DIR/.latest.json.sig.new' '$REMOTE_DIR/latest.json.sig'; \
     mv '$REMOTE_DIR/.SHA256SUMS.txt.new' '$REMOTE_DIR/SHA256SUMS.txt'"

echo "==> Published Zerminal $VERSION to $BASE_URL/latest.json"
