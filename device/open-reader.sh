#!/bin/sh
set -eu
exec 9>&-
: "${KL_CORE_SESSION_STATE:?Kindle-Legado reader requires its native recovery session}"
if [ -e "${KL_BOOK:?}" ]; then
    exec "${KL_READER:?}" --book "${KL_FONT:?}" "$KL_BOOK" "${KL_WORKER:?}" \
        "${KL_WORKER_STATE:?}" "${KL_POSITION:?}"
fi
if [ -e "${KL_CHAPTER:?}" ]; then
    exec "${KL_READER:?}" "${KL_FONT:?}" "$KL_CHAPTER" "${KL_POSITION:?}"
fi
exec "${KL_READER:?}" --library "${KL_FONT:?}" "${KL_WORKER:?}" "${KL_WORKER_STATE:?}" \
    "${KL_INBOX:?}" "${KL_PROGRESS:?}"
