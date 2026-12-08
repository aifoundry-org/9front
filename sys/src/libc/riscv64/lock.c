#include <u.h>
#include <libc.h>

/*
 * RISC-V is weakly ordered.  The kernel's unlock() executes a
 * coherence barrier before clearing the lock word; do the same
 * here, or another hart can observe the lock release before the
 * protected writes and walk a half-updated data structure.
 */

void
lock(Lock *lk)
{
	int i;

	/* once fast */
	if(!_tas(&lk->val))
		return;
	/* a thousand times pretty fast */
	for(i=0; i<1000; i++){
		if(!_tas(&lk->val))
			return;
		sleep(0);
	}
	/* now nice and slow */
	for(i=0; i<1000; i++){
		if(!_tas(&lk->val))
			return;
		sleep(100);
	}
	/* take your time */
	while(_tas(&lk->val))
		sleep(1000);
}

int
canlock(Lock *lk)
{
	return _tas(&lk->val) == 0;
}

void
unlock(Lock *lk)
{
	coherence();
	lk->val = 0;
}
