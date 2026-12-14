#!/usr/bin/env bash
ver=$(gh release view --json tagName -q .tagName | cut -c 2-)
next_tag=$(echo "${ver}" | awk -F. '{$NF = $NF + 1;} 1' OFS=.)
echo "v${next_tag}"
