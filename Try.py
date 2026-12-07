import os
import sys

cdx = sys.argv[0]
print("脚本完整路径：", cdx)

script_dir = os.path.dirname(cdx)
print("脚本所在目录：", script_dir)

os.chdir(script_dir)
print("切换后当前工作目录：", os.getcwd())
