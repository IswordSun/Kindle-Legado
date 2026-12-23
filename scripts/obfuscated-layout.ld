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
    }
}
INSERT BEFORE .text;
