#include <u.h>
#include <libc.h>

enum {
	Maxn = 4096,
	Guard = 64,
	Shift = 64,
	Bufsize = 2*Maxn + 2*Guard + 4*16,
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
	fprint(2, "memmove: %s\n", msg);
	exits("fail");
}

static uchar
pat(uchar seed, int i)
{
	return (seed + i*131 + (i>>2)*17) ^ (i>>5);
}

static void
check(char *what, void *(*fn)(void*, void*, usize), int sp, int dp, int n, int seed)
{
	int i, lo, hi;
	uchar want;
	void *r;

	if(n < 0 || sp < 0 || dp < 0 || sp+n > Bufsize || dp+n > Bufsize)
		fail("%s bad layout: sp=%d dp=%d n=%d", what, sp, dp, n);
	lo = (sp < dp ? sp : dp) - Guard;
	hi = (sp+n > dp+n ? sp+n : dp+n) + Guard;
	if(lo < 0 || hi > Bufsize)
		fail("%s no guard: sp=%d dp=%d n=%d", what, sp, dp, n);
	for(i = lo; i < hi; i++)
		buf[i] = 0xa5;
	for(i = 0; i < n; i++)
		buf[sp+i] = pat(seed, i);
	r = (*fn)(buf+dp, buf+sp, n);
	if(r != buf+dp)
		fail("%s return %p, want %p: sp=%d dp=%d n=%d",
			what, r, buf+dp, sp, dp, n);
	for(i = lo; i < hi; i++){
		if(i >= dp && i < dp+n)
			want = pat(seed, i-dp);
		else if(i >= sp && i < sp+n)
			want = pat(seed, i-sp);
		else
			want = 0xa5;
		if(buf[i] != want)
			fail("%s sp=%d dp=%d n=%d: byte %d is %.2ux, want %.2ux",
				what, sp, dp, n, i, buf[i], want);
	}
}

static void
nonoverlap(char *what, void *(*fn)(void*, void*, usize))
{
	static int lens[] = {
		255, 256, 257,
		1023, 1024, 1025,
		4095, 4096, 4097,
	};
	int a, b, dp, gap, i, n, sp;

	for(n = 0; n <= 130; n++)
		for(a = 0; a < 16; a++)
			for(b = 0; b < 16; b++){
				sp = Guard + a;
				gap = 16 + ((b - (a+n)) & 15);
				dp = sp + n + gap;
				check(what, fn, sp, dp, n, n+a+b);
				dp = Guard + a;
				sp = dp + n + gap;
				check(what, fn, sp, dp, n, n+a+b+1);
			}
	for(i = 0; i < nelem(lens); i++){
		n = lens[i];
		for(a = 0; a < 16; a += 5)
			for(b = 0; b < 16; b += 5){
				sp = Guard + a;
				gap = 16 + ((b - (a+n)) & 15);
				dp = sp + n + gap;
				check(what, fn, sp, dp, n, n+a+b);
				dp = Guard + a;
				sp = dp + n + gap;
				check(what, fn, sp, dp, n, n+a+b+1);
			}
	}
}

static void
overlap(char *what, void *(*fn)(void*, void*, usize))
{
	static int deltas[] = {
		0, 1, -1, 2, -2, 7, -7, 8, -8, 9, -9,
		15, -15, 16, -16, 17, -17,
		31, -31, 32, -32, 33, -33,
		63, -63, 64, -64,
	};
	static int lens[] = {
		255, 256, 257,
		1023, 1024, 1025,
		4095, 4096, 4097,
	};
	int a, d, dp, i, n, sp;

	for(n = 0; n <= 130; n++)
		for(a = 0; a < 16; a++)
			for(i = 0; i < nelem(deltas); i++){
				sp = Guard + Shift + a;
				dp = sp + deltas[i];
				check(what, fn, sp, dp, n, n+a+deltas[i]);
			}
	for(n = 1; n <= 130; n++)
		for(a = 0; a < 16; a++){
			sp = Guard + a;
			check(what, fn, sp, sp+n-1, n, n+a+1);
			check(what, fn, sp, sp+n, n, n+a+2);
			check(what, fn, sp, sp+n+1, n, n+a+3);
			dp = Guard + a;
			check(what, fn, dp+n-1, dp, n, n+a+4);
			check(what, fn, dp+n, dp, n, n+a+5);
			check(what, fn, dp+n+1, dp, n, n+a+6);
		}
	for(i = 0; i < nelem(lens); i++){
		n = lens[i];
		for(a = 0; a < 16; a += 5)
			for(d = 0; d < nelem(deltas); d++){
				sp = Guard + Shift + a;
				dp = sp + deltas[d];
				check(what, fn, sp, dp, n, n+a+deltas[d]);
			}
		for(a = 0; a < 16; a += 5){
			sp = Guard + a;
			check(what, fn, sp, sp+n-1, n, n+a+1);
			check(what, fn, sp, sp+n, n, n+a+2);
			check(what, fn, sp, sp+n+1, n, n+a+3);
			dp = Guard + a;
			check(what, fn, dp+n-1, dp, n, n+a+4);
			check(what, fn, dp+n, dp, n, n+a+5);
			check(what, fn, dp+n+1, dp, n, n+a+6);
		}
	}
}

void
main(void)
{
	nonoverlap("memmove", memmove);
	nonoverlap("memcpy", memcpy);
	overlap("memmove", memmove);
	if(memmove(nil, nil, 0) != nil)
		fail("memmove(nil, nil, 0) != nil");
	if(memmove(buf, buf+1, 0) != buf)
		fail("memmove n=0 return value");
	exits(nil);
}
