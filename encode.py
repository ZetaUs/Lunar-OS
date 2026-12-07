s = input(":")

# UTF‑8
b_utf8 = s.encode("utf‑8")
bin_utf8 = ' '.join(f'{x:08b}' for x in b_utf8)
print("UTF‑8:", bin_utf8)

# GBK
b_gbk = s.encode("gbk")
bin_gbk = ' '.join(f'{x:08b}' for x in b_gbk)
print("GBK  :", bin_gbk)
