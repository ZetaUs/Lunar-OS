import os
import time

t = time.strftime("%Y-%m-%d %H:%M:%S", time.localtime())

print(f"The Program is open. time:{t}")
cd = os.getcwd()
os.chdir(cd)
print(cd)
os.system("git rm -r --cached .")
os.system("git add .")
os.system(f'git commit -m "Update {t}"')
os.system("git push origin main")
print("Run is stop.")
