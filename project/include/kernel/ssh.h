#ifndef NYRF_SSH_H
#define NYRF_SSH_H

/* ssh [-p port] [user@]host: a terminal on another computer
 * (kernel/net/ssh.c). The shell's ssh command. */
int ssh_main(int argc, char **argv);

#endif /* NYRF_SSH_H */
