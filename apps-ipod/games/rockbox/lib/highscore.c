/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2005 Linus Nielsen Feltzing
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 *
 ****************************************************************************/
#include "games/rockbox/rbport.h"
#include "highscore.h"

static bool highscore_updated = false;

int highscore_save(char *filename, struct highscore *scores, int num_scores)
{
    int i;
    int fd;
    int rc;
    char buf[80];

    if(!highscore_updated)
        return 1;

    fd = open(filename, O_WRONLY|O_CREAT, 0666);
    if(fd < 0)
        return -1;
    
    for(i = 0;i < num_scores;i++)
    {
        snprintf(buf, sizeof(buf), "%d:%d:%s\n",
                     scores[i].score, scores[i].level, scores[i].name);
        rc = write(fd, buf, strlen(buf));
        if(rc < 0)
        {
            close(fd);
            return -2;
        }
    }
    close(fd);
    highscore_updated = false;
    return 0;
}

int highscore_load(char *filename, struct highscore *scores, int num_scores)
{
    int i;
    int fd;
    char buf[80];
    char *score, *level, *name;

    memset(scores, 0, sizeof(struct highscore)*num_scores);

    fd = open(filename, O_RDONLY);
    if(fd < 0)
        return -1;

    i = 0;
    while(read_line(fd, buf, sizeof(buf)) > 0 && i < num_scores)
    {
        DEBUGF("%s\n", buf);

        if ( !settings_parseline(buf, &score, &level) )
            continue;
        if ( !settings_parseline(level, &level, &name) )
            continue;

        scores[i].score = atoi(score);
        scores[i].level = atoi(level);
        strlcpy(scores[i].name, name, sizeof(scores[i].name));
        i++;
    }
    close(fd);
    highscore_updated = false;
    return 0;
}

int highscore_update(int score, int level, const char *name,
                     struct highscore *scores, int num_scores)
{
    int pos;
    struct highscore *entry;
    
    if (!highscore_would_update(score, scores, num_scores))
        return -1;

    pos = num_scores-1;
    while (pos > 0 && score > scores[pos-1].score)
    {
        /* move down one */
        memcpy((void *)&scores[pos], (void *)&scores[pos-1],
                   sizeof(struct highscore));
        pos--;
    }
    
    entry = scores + pos;
    entry->score = score;
    entry->level = level;
    strlcpy(entry->name, name, sizeof(entry->name));

    highscore_updated = true;
    return pos;
}

bool highscore_would_update(int score, struct highscore *scores,
                            int num_scores)
{
    return (num_scores > 0) && (score > scores[num_scores-1].score);
}

#define MARGIN 5
void highscore_show(int position, struct highscore *scores, int num_scores,
                    bool show_level)
{
    int i, w, h;
#if defined(HAVE_LCD_COLOR) || LCD_DEPTH >= 2
    unsigned bgcolor = lcd_get_background();
    unsigned fgcolor = lcd_get_foreground();
#ifdef HAVE_LCD_COLOR
    lcd_set_background(LCD_BLACK);
    lcd_set_foreground(LCD_WHITE);
#else
    lcd_set_background(LCD_WHITE);
    lcd_set_foreground(LCD_BLACK);
#endif
#endif
    lcd_clear_display();

    lcd_setfont(FONT_UI);
    lcd_getstringsize("High Scores", &w, &h);
    /* check wether it fits on screen */
    if ((4*h + h*(num_scores-1) + MARGIN) > LCD_HEIGHT) {
        lcd_setfont(FONT_SYSFIXED);
        lcd_getstringsize("High Scores", &w, &h);
    }
    lcd_putsxy(LCD_WIDTH/2-w/2, MARGIN, "High Scores");
    lcd_putsxy(LCD_WIDTH/4-w/4,2*h, "Score");
    
    if(show_level) {
        lcd_putsxy(LCD_WIDTH*3/4-w/4,2*h, "Level");
    }

    for (i = 0; i<num_scores; i++)
    {
#ifdef HAVE_LCD_COLOR
        if (i == position) {
            lcd_set_foreground(LCD_RGBPACK(245,0,0));
        }
#endif
        lcd_putsxyf (MARGIN,3*h + h*i, "%d)", i+1);
        lcd_putsxyf (LCD_WIDTH/4-w/4,3*h + h*i, "%d", scores[i].score);
        
        if(show_level) {
            lcd_putsxyf (LCD_WIDTH*3/4-w/4,3*h + h*i, "%d", scores[i].level);
        }
        
        if(i == position) {
#ifdef HAVE_LCD_COLOR
            lcd_set_foreground(LCD_WHITE);
#else
            lcd_hline(MARGIN, LCD_WIDTH-MARGIN*2, 3*h + h*(i+1) - 1);
#endif
        }
    }
    lcd_update();
    sleep(HZ/2);
    button_clear_queue();
    button_get(true);
    lcd_setfont(FONT_SYSFIXED);
#if defined(HAVE_LCD_COLOR) || LCD_DEPTH >= 2
    lcd_set_background(bgcolor);
    lcd_set_foreground(fgcolor);
#endif
}
