import os
import sys

cdx = sys.argv[0]
print(cdx)
cd = os.path.dirname(cdx)
print(cd)
os.chdir(cd)