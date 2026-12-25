SECTIONS {
    .text.reordered : {
        *(SORT_BY_NAME(.text.kl.*[5a1e]))
        *(SORT_BY_NAME(.text.*[5a1e]E))
        *(SORT_BY_NAME(.text.kl.*[b704]))
        *(SORT_BY_NAME(.text.*[b704]E))
        *(SORT_BY_NAME(.text.kl.*[9c2f]))
        *(SORT_BY_NAME(.text.*[9c2f]E))
        *(SORT_BY_NAME(.text.kl.*[38d6]))
        *(SORT_BY_NAME(.text.*[38d6]E))
        /* Rust v0 symbols start with _R and have no fixed trailing hash. */
        *(SORT_BY_NAME(.text._R*))
    }
}
INSERT BEFORE .text;
