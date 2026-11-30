#define SBRK_ERROR ((char *)-1)

// TASK 4 - add rusage and system call prototype
struct rusage; // allows rusage to be used in user code
int wait2(int*, struct rusage*); // similar to an interface in Java; prototype for wait2 function

// PA2 TASK 1 - add pstat prototype
struct pstat;

struct stat;

// system calls
int fork(void);
int exit(int) __attribute__((noreturn));
int wait(int *);
int pipe(int *);
int write(int, const void *, int);
int read(int, void *, int);
int close(int);
int kill(int);
int exec(const char *, char **);
int open(const char *, int);
int mknod(const char *, short, short);
int unlink(const char *);
int fstat(int fd, struct stat *);
int link(const char *, const char *);
int mkdir(const char *);
int chdir(const char *);
int dup(int);
int getpid(void);
char *sys_sbrk(int, int);
int pause(int);
int uptime(void);
int sync(void);
int getprocs(struct pstat*); // PA2 TASK 1 - include getprocs() as a system call so user programs can call it
int getpriority(void); // PA2 TASK 2 - include getpriority() as a system call so user programs can call it
int setpriority(int); // PA2 TASK 2 - include setpriority() as a system call so user programs can call it
int rename(const char*, const char*); // PA5 TASK 1-2 - include rename() as a system call so other programs can call it

// ulib.c
int stat(const char *, struct stat *);
char *strcpy(char *, const char *);
void *memmove(void *, const void *, int);
char *strchr(const char *, char c);
int strcmp(const char *, const char *);
char *gets(char *, int max);
uint strlen(const char *);
void *memset(void *, int, uint);
int atoi(const char *);
int memcmp(const void *, const void *, uint);
void *memcpy(void *, const void *, uint);
char *sbrk(int);
char *sbrklazy(int);

// printf.c
void fprintf(int, const char *, ...) __attribute__((format(printf, 2, 3)));
void printf(const char *, ...) __attribute__((format(printf, 1, 2)));

// umalloc.c
void *malloc(uint);
void free(void *);

