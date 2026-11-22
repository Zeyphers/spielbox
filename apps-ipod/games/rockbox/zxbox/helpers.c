#include "zxconfig.h"
#include "helpers.h"

int my_getc(int fd){
    unsigned char c;
    if ( read(fd, &c, 1) )
        return c;
    else
        return EOF;
}

off_t my_ftell(int fd){
    return lseek(fd, 0, SEEK_CUR);
}

int my_putc(char c , int fd){
    return write(fd,&c,1);
}

static char *offset;
static size_t totalSize;

/* The buffer is new each launch; the last one's is gone. */
void my_malloc_reset(void)
{
    offset = NULL;
    totalSize = 0;
}

void *my_malloc(size_t size)
{
    char *ret;

    int remainder = size % 4;

    size = size + 4-remainder;

    if (offset == NULL)
    {
        offset = plugin_get_audio_buffer(&totalSize);
    }

    if (size + 4 > totalSize)
    {
        /* We've made our point. */
        return NULL;
    }

    ret = offset + 4;
    *((unsigned int *)offset) = size;

    offset += size + 4;
    totalSize -= size + 4;
    return ret;

}
