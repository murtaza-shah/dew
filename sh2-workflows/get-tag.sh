#!/usr/bin/env bash
ver=$(gh release view --json tagName -q .tagName | cut -c 2-)
next_ver=$(echo ${ver} | awk -F. '{$NF = $NF + 1;} 1' OFS=.)

echo $next_ver > ./next_version.txt


