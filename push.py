import os
import time

t = time.strftime("%Y-%m-%d %H:%M:%S", time.localtime())

print(f"The Program is open. time:{t}")
os.system("git rm --rf --cached .")
os.system("git add .")
os.system(f'git commit -m "Update {t}"')
os.system("git push origin main")
print("Run is stop.")
