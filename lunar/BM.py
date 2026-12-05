# Zeta 算法型数字编码，无大字典
KEY = 7391  # 你的密钥，可以自己改成别的整数

def encode(text: str) -> str:
    """文字 → 纯数字串"""
    parts = []
    for ch in text:
        c = ord(ch)
        # 混淆计算
        val = (c * KEY + 2048) % 100000
        # 固定5位，前面补0，保证切分稳定
        parts.append(f"{val:05d}")
    return "".join(parts)

def decode(code_str: str) -> str:
    """数字串 → 文字，每5位一组"""
    if len(code_str) % 5 != 0:
        raise ValueError("编码长度必须是5的倍数")
    res = []
    mod = 100000
    # 求逆运算： (c * KEY + 2048) ≡ val (mod mod)
    # 这里 KEY 和 mod 要互质才能求逆
    inv_key = pow(KEY, -1, mod)
    for i in range(0, len(code_str), 5):
        seg = int(code_str[i:i+5])
        raw = ((seg - 2048) * inv_key) % mod
        res.append(chr(raw))
    return "".join(res)


if __name__ == "__main__":
    while True:
        print("\n===== Zeta 算法编码 =====")
        print("1 文字编码")
        print("2 数字解码")
        print("0 退出")
        op = input("选择：")
        if op == "1":
            s = input("输入文字：")
            print("编码结果：", encode(s))
        elif op == "2":
            num = input("输入数字串：")
            try:
                print("还原：", decode(num))
            except Exception as e:
                print("错误：", e)
        elif op == "0":
            break
