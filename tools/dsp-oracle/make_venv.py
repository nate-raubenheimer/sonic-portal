"""Creates the venv that runs the oracle. Does nothing when the venv already has this requirements.txt.

Run: python3 make_venv.py VENV_DIR
ctest runs it as golden.venv (core/tests/golden/tests.cmake) before golden.oracle and golden.export.
The copy of requirements.txt in VENV_DIR is the stamp that says the venv is current.
"""
import os
import shutil
import subprocess
import sys
import venv

requirements = os.path.join(os.path.dirname(os.path.abspath(__file__)), "requirements.txt")
target = sys.argv[1]
stamp = os.path.join(target, "requirements.txt")
with open(requirements) as fh:
    wanted = fh.read()
if os.path.exists(stamp):
    with open(stamp) as fh:
        if fh.read() == wanted:
            print(f"{target} is up to date")
            sys.exit(0)
shutil.rmtree(target, ignore_errors=True)
venv.create(target, with_pip=True)
python = os.path.join(target, "Scripts" if os.name == "nt" else "bin", "python")
subprocess.run([python, "-m", "pip", "install", "--disable-pip-version-check", "-q", "-r", requirements], check=True)
shutil.copy(requirements, stamp)
print(f"{target} created")
