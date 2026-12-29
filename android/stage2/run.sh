#!/usr/bin/env bash
# Android port, stage 2, second step: start the game on the phone with no
# picture and no sound, to see that it boots and how fast the phone runs it.
#   bash android/stage2/run.sh [path to srally2.zip]
SR2_RUN=1 exec bash "$(dirname "${BASH_SOURCE[0]}")/check.sh" "$@"
