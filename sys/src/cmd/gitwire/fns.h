/* wire.c */
char*	wirestart(Conn*, int);
char*	wirebody(Conn*);
long	wireread(Conn*, char*, long);
long	wirewrite(Conn*, char*, long);
void	wireend(Conn*);
int	smartwire(char*);
void	reapsess(int);
