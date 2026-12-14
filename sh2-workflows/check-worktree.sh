#!/usr/bin/env bash

check_clean() {
	if [ -z "$(git status --porcelain)" ]; then
		echo "Working tree is clean"
		return 0
	else
		echo "Working tree is dirty"
		return 1
	fi
}

check_clean
