#!/bin/bash

VALID_ARGS=$(getopt -o e: --long env_path -- "$@")
if [[ $? -ne 0 ]]; then
    exit 1;
fi

ENV_PATH=""
SCRIPT_DIR="$( cd "$( dirname "${BASH_SOURCE[0]}" )" &> /dev/null && pwd )"

eval set -- "$VALID_ARGS"
while [ : ]; do
  case "$1" in
    -e | --env_path)
        ENV_PATH="$2"
        shift 2
        ;;
    --) shift; 
        break 
        ;;
  esac
done

set -a
source "$ENV_PATH/bin/activate"
set +a

output_dir="$SCRIPT_DIR/dist"
echo "Building wheel in $output_dir"

python3 -m build

wheel="$(find ./dist -name "*.whl" -type f -print0  | xargs -0 stat -c"%Y %y %n" | sort -rn | head -n 1 | awk '{print $5}')"
unversioned="$(echo "$wheel" | sed -E 's/-.*/.whl/')"
unversioned="$(basename "$unversioned")"

cp "$wheel" "$output_dir/$unversioned"

echo "Built wheel: $wheel"
echo "Unversioned wheel: $unversioned"
