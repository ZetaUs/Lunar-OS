import os
import sys
import time

t = time.strftime("%Y-%m-%d %H:%M:%S", time.localtime())

print(f"The Program is open. time:{t}")
cdx = sys.argv[0]
cdo = os.path.dirname(cdx)
cd = os.chdir(cdo)
os.system(f"cd {cd}")
os.system("git rm -r --cached .")
os.system("git add .")
os.system(f'git commit -m "Update {t}"')
os.system("git push origin main")
print("Run is stop.")
