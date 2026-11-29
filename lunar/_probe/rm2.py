P = "kernel.c"
s = open(P, encoding="utf-8", newline="\n").read()

OLD = "static int g_status_y;"
assert OLD in s
s = s.replace(OLD + "\n", "")

OLD2 = """    g_spin_r   = spin_r;
    g_status_y = spin_cy + spin_r + 34;"""
NEW2 = """    g_spin_r   = spin_r;"""
assert OLD2 in s
s = s.replace(OLD2, NEW2)

OLD3 = """#define COLOR_TEXT_SOFT     RGB(168, 174, 190)   /* 说明文字柔和灰 */
"""
assert OLD3 in s
s = s.replace(OLD3, "")

open(P, "w", encoding="utf-8", newline="\n").write(s)
print("OK cleanup")