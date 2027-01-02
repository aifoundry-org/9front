#include <u.h>
#include <libc.h>

enum {
	Maxn = 4096,
	Guard = 64,
	Bufsize = Maxn + 2*Guard + 4*16,
};

static uchar buf[Bufsize];

static void
fail(char *fmt, ...)
{
	va_list arg;
	char msg[256];

	va_start(arg, fmt);
	vseprint(msg, msg+sizeof msg, fmt, arg);
	va_end(arg);
	fprint(2, "memset: %s\n", msg);
	exits("fail");
}

static uchar
guard(int seed, int i)
{
	return (seed + i*29) ^ 0x5a;
}

static void
check(int sp, int n, int c, int seed)
{
	int i, lo, hi;
	uchar want;
	void *r;

	if(n < 0 || sp < 0 || sp+n > Bufsize)
		fail("bad layout: sp=%d n=%d", sp, n);
	lo = sp - Guard;
	hi = sp + n + Guard;
	if(lo < 0 || hi > Bufsize)
		fail("no guard: sp=%d n=%d", sp, n);
	for(i = lo; i < hi; i++)
		buf[i] = guard(seed, i);
	r = memset(buf+sp, c, n);
	if(r != buf+sp)
		fail("return %p, want %p: sp=%d n=%d c=%d",
			r, buf+sp, sp, n, c);
	want = c;
	for(i = lo; i < hi; i++){
		if(i >= sp && i < sp+n){
			if(buf[i] != want)
				fail("sp=%d n=%d c=%d: byte %d is %.2ux, want %.2ux",
					sp, n, c, i, buf[i], want);
		}else if(buf[i] != guard(seed, i))
			fail("sp=%d n=%d c=%d: guard byte %d is %.2ux, want %.2ux",
				sp, n, c, i, buf[i], guard(seed, i));
	}
}

void
main(void)
{
	static int cs[] = {
		0, 1, 0x7f, 0x80, 0xff,
		-1, 0x100, 0x12345678, 0xdeadbeef,
	};
	static int lens[] = {
		255, 256, 257,
		1023, 1024, 1025,
		4095, 4096, 4097,
	};
	int a, c, i, n, sp;

	for(n = 0; n <= 130; n++)
		for(a = 0; a < 16; a++)
			for(i = 0; i < nelem(cs); i++){
				sp = Guard + a;
				check(sp, n, cs[i], n+a+i);
			}
	for(i = 0; i < nelem(lens); i++){
		n = lens[i];
		for(a = 0; a < 16; a += 5)
			for(c = 0; c < nelem(cs); c++){
				sp = Guard + a;
				check(sp, n, cs[c], n+a+c);
			}
	}
	if(memset(nil, 0x55, 0) != nil)
		fail("memset(nil, 0x55, 0) != nil");
	if(memset(buf, 0x55, 0) != buf)
		fail("memset n=0 return value");
	exits(nil);
}
