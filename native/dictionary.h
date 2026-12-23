#ifndef KL_DICTIONARY_H
#define KL_DICTIONARY_H
#include "reader/selection.h"
#include <time.h>

typedef struct {
    char term[81], meaning[4096], book[256], example[481];
    int hits, saved, mastered, manual;
} kl_word;

typedef struct {
    char term[81];
    time_t changed;
    int mastered;
} kl_word_row;

int kl_dictionary_lookup(const char *path, const char *state, const kl_core_reader *reader,
                         const kl_core_selection *selection, const char *book, kl_word *word);
int kl_word_store(const char *state, kl_word *word);
int kl_word_remove(const char *state, kl_word *word);
int kl_word_master(const char *state, kl_word *word);
int kl_word_read(const char *state, const kl_word_row *row, kl_word *word);
int kl_words_list(const char *state, kl_word_row **list, size_t *count);
#endif
