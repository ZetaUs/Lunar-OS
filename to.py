import os

allow_exts = {".keep", ".kt", ".xml", ".md", ".gradle", ".kts", ".properties", ".toml", ".ld", ".asm", ".h", ".sh", ".c"}

def lf_to_crlf(filepath):
    try:
        with open(filepath, "r", encoding="utf-8") as f:
            text = f.read()
        fixed = text.replace("\r\n", "\n").replace("\n", "\r\n")
        with open(filepath, "w", encoding="utf-8", newline="") as f:
            f.write(fixed)
        print(f"OK: {filepath}")
    except Exception as e:
        print(f"ERR: {filepath} -> {e}")

def scan(root):
    for dirpath, _, filenames in os.walk(root):
        for name in filenames:
            ext = os.path.splitext(name)[1].lower()
            if ext in allow_exts:
                full = os.path.join(dirpath, name)
                lf_to_crlf(full)

if __name__ == "__main__":
    scan(".")
    print("\n全部处理完毕")
