#!/bin/bash
# Bash version 3.2+ is required for regexp
set -e

usage() {
  cat <<EOS
Usage:
  $0 VERSION         Start the publish workflow, which does the whole release
  $0 --copy VERSION  Only copy the release files to pub/ruby

VERSION is like 3.0.0 or 3.0.0-rc1.

Leave releases to the publish workflow. Use --copy only when there is no other
way, such as during a GitHub Actions outage, and run $0 VERSION
after the outage to do the rest.
EOS
}

EXTS='.tar.gz .tar.xz .zip'
if [[ -n $AWS_ACCESS_KEY_ID ]]; then
  AWS_CLI_OPTS=""
else
  AWS_CLI_OPTS="--profile ruby"
fi

if [[ $1 == --copy ]]; then
  copy=1
  shift
fi

ver=$1
if [[ -z $ver ]]; then
  usage
  exit 1
fi
if [[ $ver =~ ^([1-9]\.[0-9])\.([0-9]|[1-9][0-9]|0-(preview[1-9]|rc[1-9]))$ ]]; then
  :
else
  echo $ver is not valid release version
  exit 1
fi

short=${BASH_REMATCH[1]}
echo $ver
echo $short

# The publish workflow runs this script with --copy and then everything else
# a release needs.
if [[ -z $copy ]]; then
  if ! gh workflow run publish.yml -R ruby/ruby -f version=$ver; then
    echo "Run it from https://github.com/ruby/ruby/actions/workflows/publish.yml instead"
    echo "If GitHub Actions is down and there is no other way, use: $0 --copy $ver"
    exit 1
  fi
  echo "The publish workflow does the rest: https://github.com/ruby/ruby/actions/workflows/publish.yml"
  echo "If it cannot run because of an outage, use: $0 --copy $ver"
  exit
fi

for ext in $EXTS; do
  aws $AWS_CLI_OPTS s3 cp s3://ftp.r-l.o/pub/tmp/ruby-$ver-draft$ext s3://ftp.r-l.o/pub/ruby/$short/ruby-$ver$ext
done
