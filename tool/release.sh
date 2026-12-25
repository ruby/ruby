#!/bin/bash
# Bash version 3.2+ is required for regexp
set -e

usage() {
  cat <<EOS
Usage:
  $0 VERSION         Start the publish workflow, which does the whole release
  $0 --copy VERSION  Only copy the release files and the mswin packages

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

[[ $GITHUB_ACTIONS == true ]] && exit

# In the publish workflow ruby/actions does the rest instead, and also signs
# and runs the packages.
publish_mswin() {
  local pkg=ruby-$ver-$1-mswin64_140 dir=pub/ruby/binaries/mswin64 err file
  if err=$(aws $AWS_CLI_OPTS s3api head-object --bucket ftp.r-l.o --key $dir/$pkg.zip 2>&1); then
    echo "$pkg is already published"
    return
  elif [[ $err != *404* ]]; then
    echo "$err"
    return 1
  fi

  aws $AWS_CLI_OPTS s3 cp s3://ftp.r-l.o/pub/tmp/$pkg-draft.zip $pkg.zip || return 1
  aws $AWS_CLI_OPTS s3 cp s3://ftp.r-l.o/pub/tmp/$pkg-draft.zip.sha256 $pkg.zip.sha256 || return 1
  shasum -a 256 -c $pkg.zip.sha256 || return 1
  # A package from before the tag was re-cut may still be staged.
  if ! unzip -p $pkg.zip "$pkg/bin/*ruby*.dll" | grep -a -q $commit; then
    echo "$pkg was not built from $commit"
    return 1
  fi

  # The index needs a checksum for every zip, so it goes first.
  for file in $pkg.zip.sha256 $pkg.zip; do
    aws $AWS_CLI_OPTS s3 cp $file s3://ftp.r-l.o/$dir/$file || return 1
    curl -sS -X PURGE -H "Fastly-Soft-Purge:1" https://cache.ruby-lang.org/$dir/$file || :
  done
}

tag=$(ruby tool/ruby-version.rb tag $ver)
# The peeled line of an annotated tag comes last.
commit=$(git ls-remote https://github.com/ruby/ruby "refs/tags/$tag" "refs/tags/$tag^{}" | tail -n 1 | cut -f 1)
if [[ -z $commit ]]; then
  echo "Skipped the mswin packages because $tag was not found on GitHub"
  exit 1
fi

tmp=$(mktemp -d)
cd $tmp
status=0
for arch in x64 arm64; do
  publish_mswin $arch || status=1
done
rm -r $tmp
exit $status
