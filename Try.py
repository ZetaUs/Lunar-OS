import os
import sys

cdx = sys.argv[0]
cdo = os.path.dirname(cdx)
cd = os.chdir(cdo)
print(cd)
os.system(f"cd {cd}")