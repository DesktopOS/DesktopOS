#!/bin/sh

cd /Users/andrew/DesktopOS
if [ `/sbin/md5 < DesktopOS.img` != `/sbin/md5 < DesktopOS.img.old` ]
then
	cd /Users/andrew/DesktopOS\ Backups
	mkdir `date +%Y`
	cd `date +%Y`
	mkdir `date +%B`
	cd `date +%B`
	mkdir `date +%d`
	cd `date +%d`
	cp -R /Users/andrew/DesktopOS/* .
	rm DesktopOS.img.old
	cp -f DesktopOS.img /Users/andrew/DesktopOS/DesktopOS.img.old
fi
