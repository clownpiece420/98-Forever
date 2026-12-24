all: smoke.img

smoke.img: smoke.asm
	nasm -f bin -o smoke.img smoke.asm

clean:
	rm -f smoke.img

.PHONY: all clean
