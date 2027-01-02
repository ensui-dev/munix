# @NAME@

A firmware built on [MUNIX](https://github.com/ensui-dev/munix), which lies in `munix/` at one exact commit.

```
git submodule update --init
make                            # build/@NAME@/@FILE@.IMG
```
It needs `arm-none-eabi-gcc`, `make` and Python 3.11 or newer.

| Folder | Holds |
|---|---|
| `parts/` | this firmware's own parts; `parts/@NAME@/main.c` is the program |
| `image.toml` | the board and the parts in the image |
| `munix/` | the kernel, the drivers and the services |
