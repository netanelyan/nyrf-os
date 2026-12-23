# Welcome to nyrf OS

This is your home directory, `~`. Everything here lives in memory
for now: it is all back as it was the next time the machine starts.

## Getting around

    ls            what is here; `ls -l` for sizes and dates
    cd notes      go into a directory; `cd ..` back up, `cd` home
    tree          everything under here
    cat file      print a file
    edit file     change it: ^S saves, ^Q quits

## Files and pipes

    echo hello > hi.txt        write a file
    echo again >> hi.txt       add to it
    grep sched < notes/ideas.md
    ls -l | sort -n | tail 3

## Making it yours

`~/.nyshrc` runs every time the shell starts. `theme`, `prompt`
and `font` change how it looks; put the ones you like in there.

Type `help` for every command.
