
import os,sys
import subprocess
import zipfile

if len(sys.argv) < 3:
	sys.stderr.write("Usage: %s <out.ora> <in0.png> [in1.png]...\n" % sys.argv[0])
	sys.exit(1)

pngs = sys.argv[2:]
assert len(pngs)>0

width, height = map(int, subprocess.check_output(["identify", "-format", "%wx%h", pngs[0]]).decode().split("x"))

with zipfile.ZipFile(sys.argv[1], 'w') as z:
	z.writestr("mimetype", "image/openraster")
	xml = """<?xml version='1.0' encoding='UTF-8'?>\n
<image version="0.0.4" w="%d" h="%d" xres="600" yres="600">
<stack>
""" % (width, height)
	for png in pngs:
		xml += """<layer name="%s" src="data/%s" opacity="%f" composite-op="svg:plus" />""" % (os.path.splitext(png)[0], png, 1/len(pngs))
	xml += """<layer name="bg" src="data/bg.png" />"""
	xml += "</stack></image>"
	z.writestr("stack.xml", xml)
	for png in pngs:
		z.writestr("data/%s" % png, open(png,"rb").read())
	os.system("magick -size %dx%d xc:black _bg.png" % (width,height))
	z.writestr("data/bg.png", open("_bg.png","rb").read())
	os.system("rm _bg.png")
	# XXX these are wrong
	z.writestr("Thumbnails/thumbnail.png", open(pngs[0],"rb").read())
	z.writestr("mergedimage.png", open(pngs[0],"rb").read())

