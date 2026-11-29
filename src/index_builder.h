#ifndef INDEX_BUILDER_H
#define INDEX_BUILDER_H

#include <array_list.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    const char *start;  // Pointer to the first character of the token within the text file
    size_t length;      // Length of the token
    size_t byte_offset; // byte offset from first character of the document (text_file_ptr - token.start)
} Token;

// Information about each indexed document
typedef struct {
    uint32_t doc_id;    // Sequential ID
    char *name;         // Name of the document file
    size_t total_words; // Total word count in document
} BuildDoc;

// Occurences of a word within a specific document
typedef struct {
    uint32_t doc_id;
    ArrayList *offsets; // Dynamic array of byte offsets (uint64_t)
} BuildPosting;

// The entry stored in the hash map bucket for a word
typedef struct {
    char *token_string; // Actual word being searched
    uint64_t hash;
    ArrayList *postings; // ArrayList of BuildPosting items
} BuildTerm;

#endif
