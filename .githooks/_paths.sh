# Sourced by every hook here: the path and key patterns, and the proofs that they match.
# NO LITERAL PATH OR KEY OF ANY SHAPE MAY APPEAR IN THIS DIRECTORY: the hooks scan
# themselves, so every probe is assembled from pieces and needs no self-exemption.

# A drive letter, a POSIX home or mount, an MSYS drive. The leading guard keeps
# https:// and file:// out, and before a backslash escape a format's `%s:` and a regex's
# inline flags (`(?i:`, `(?-i:`); two characters after the MSYS drive keep sed expressions
# out. The MSYS guard also skips a `+` (base64 data carries `+/x/abc/` runs) and a `>`,
# so a placeholder followed by a one-letter folder (`<TOKEN>/x/bar/`) passes.
gv_drive='(^|[^A-Za-z0-9_%?-])[A-Za-z]:[\\/]'
gv_home='(^|[^A-Za-z0-9_/])(/home/|/Users/|/Volumes/|/mnt/)[A-Za-z0-9._-]+'
gv_msys='(^|[^A-Za-z0-9_/+>])/(cygdrive/)?[a-z]/[A-Za-z0-9._-]{2,}/'
# One alternation, never three -e: git grep runs several patterns line by line on its slow
# path, an order of magnitude slower than the one pattern.
gv_path="$gv_drive|$gv_home|$gv_msys"
# Not matched: a UNC share (collides with escaped backslashes), a relative path that climbs
# out of the repository, and a path in a binary file (git grep -I skips it).

# A typo in a pattern, or a grep without -E, would report a clean repository: prove first.
# Four lines must match; the fifth holds every shape that must pass.
gv_prove() {
	bs='\'
	who='someone'
	mount='d/Projects'
	drv='d'
	probe="C:${bs}Users${bs}${who}
/home/${who}
/mnt/${mount}
/${drv}/Projects/demo/
https://ok file://ok sed 's/a/b/g' /tmp/x /usr/bin/env <ROOT>/lib/a.onnx <ROOT>/x/bar/y fmt %s:${bs}n re (?i:${bs}d) (?-i:${bs}bx) b64 Ab+/M/xy9/Q="
	hits=$(printf '%s\n' "$probe" | grep -ciE -e "$gv_path" || true)
	if [ "$hits" != "4" ]; then
		echo "$1: the path patterns matched $hits of 4 probe lines -- the check is broken," >&2
		echo "so it is refusing rather than passing. Fix .githooks/_paths.sh." >&2
		exit 1
	fi
}

# Exit 1 is "no match"; above it the search did not happen, and `|| true` would turn a bad
# revision into a clean verdict. The trailing newline keeps concatenated calls one per line.
gv_grep() {
	gv_st=0
	gv_out=$(git grep -nIiE -e "$gv_path" "$@") || gv_st=$?
	if [ "$gv_st" -gt 1 ]; then
		echo "the path scan itself failed (git grep exit $gv_st) -- refusing rather than" >&2
		echo "reporting clean. Arguments were: $*" >&2
		exit 1
	fi
	if [ -n "$gv_out" ]; then
		printf '%s\n' "$gv_out" | cut -c1-240
	fi
	return 0
}

# Past ~600 revisions the argument list overflows and git returns no verdict: one call per
# commit above the cap. A `for`, not `while read`, so a failure exits the hook, not a subshell.
gv_grep_commits() {
	gv_n=$(printf '%s\n' "$1" | grep -c . || true)
	if [ "$gv_n" -le 500 ]; then
		gv_grep $1 -- .
	else
		echo "scanning $gv_n commits one at a time, this takes a moment." >&2
		for gv_c in $1; do
			gv_grep "$gv_c" -- .
		done
	fi
}

# Text that is not in a file yet: a commit message, an annotated tag's message.
gv_grep_text() {
	printf '%s\n' "$1" | grep -niE -e "$gv_path" || true
}

# Names that must never be tracked: .env (only an .env.example may be committed), key
# and certificate files, an ssh identity, and anything under .keys/. Reads names on stdin.
gv_secret_names() {
	grep -E '(^|/)\.env(\.[A-Za-z0-9_-]+)?$|\.key$|\.pem$|\.p12$|(^|/)id_(rsa|ed25519)$|(^|/)\.keys/' \
		| grep -vE '(^|/)\.env\.example$' || true
}

gv_secrets() {
	git ls-files --cached | gv_secret_names
}

# The same proof for the name list: five names must be caught, five must pass.
gv_prove_secrets() {
	bad=$(printf '%s\n' '.env' 'server/.env.local' 'a/b/site.key' 'deploy.pem' '.keys/x' \
		| gv_secret_names | grep -c . || true)
	good=$(printf '%s\n' '.env.example' 'server/env.py' 'docs/bugs.md' 'web/keys/a.png' 'web/src/keys.ts' \
		| gv_secret_names | grep -c . || true)
	if [ "$bad" != "5" ] || [ "$good" != "0" ]; then
		echo "$1: the secrets-file check caught $bad of 5 bad names and $good of 5 good ones" >&2
		echo "-- the check is broken, so it is refusing rather than passing. Fix .githooks/_paths.sh." >&2
		exit 1
	fi
}

# A key pasted into a tracked source file passes any name check. Vendor prefix plus length
# only: bare entropy matches hashes and base64 and gets --no-verify'd into uselessness.
# Every prefix here is followed by `[` or a backslash, which no alternative admits, so this
# line never matches itself; an alternative ending in a literal breaks that. A prefix inside a
# word is not one: a slug like `...-model-<32 hex>` passes.
gv_token='(^|[^A-Za-z0-9])(sk-[A-Za-z0-9_-]{32,}|AIza[0-9A-Za-z_-]{35}|xai-[A-Za-z0-9]{32,}|gsk_[A-Za-z0-9]{40,}|hf_[A-Za-z0-9]{34}|gh[pousr]_[A-Za-z0-9]{36}|github_pat_[A-Za-z0-9_]{22,}|xox[abprs]-[A-Za-z0-9-]{10,}|AKIA[0-9A-Z]{16}|-----BEGIN [A-Z ]*PRIVATE KEY-----)'

# A typo here reports a clean repository too; the probe keys are built from pieces.
gv_prove_tokens() {
	pad='ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789abcdefghij'
	sk='sk-'
	goog='AIza'
	aws='AKIA'
	hf='hf_'
	probe="key = ${sk}${pad}
url = ${goog}${pad}
id  = ${aws}0123456789ABCDEF
token = ${hf}${pad}
HF_TOKEN=
placeholder ${sk}your-key-here
link = models/flask-photoscan-${pad}"
	hits=$(printf '%s\n' "$probe" | grep -cE "$gv_token" || true)
	if [ "$hits" != "4" ]; then
		echo "$1: the key patterns matched $hits of 4 probe lines -- the check is broken," >&2
		echo "so it is refusing rather than passing. Fix .githooks/_paths.sh." >&2
		exit 1
	fi
}

# Case-sensitive (-i would match prose), and file:line only: echoing the line would put
# the key in a terminal, a scrollback and a bug report.
gv_token_grep() {
	gv_st=0
	gv_out=$(git grep -nIE -e "$gv_token" "$@") || gv_st=$?
	if [ "$gv_st" -gt 1 ]; then
		echo "the key scan itself failed (git grep exit $gv_st) -- refusing rather than" >&2
		echo "reporting clean. Arguments were: $*" >&2
		exit 1
	fi
	if [ -n "$gv_out" ]; then
		printf '%s\n' "$gv_out" | cut -d: -f1,2
	fi
	return 0
}

# The same argument-list cap as gv_grep_commits.
gv_token_grep_commits() {
	gv_n=$(printf '%s\n' "$1" | grep -c . || true)
	if [ "$gv_n" -le 500 ]; then
		gv_token_grep $1 -- .
	else
		for gv_c in $1; do
			gv_token_grep "$gv_c" -- .
		done
	fi
}

# Commit subjects are English. Judged by the Cyrillic SHARE of letters, never one letter,
# so a proper noun passes; quoted spans are cut first, so naming a quoted string passes.
# Counted in lead bytes \320-\323 (U+0400-U+04FF): a bracket class mixing scripts counts
# UTF-8 bytes in the C locale and gives a meaningless number. Only the subject is judged:
# no file's language is checked.
gv_cyr_max=40

# Quoted spans are cut first: "...", '...', `...` and the guillemets (\xc2\xab ... \xc2\xbb),
# in the C locale so the escapes are bytes whatever the user's locale is.
gv_cyr_share() {
	bare=$(printf '%s' "$1" | LC_ALL=C sed -e 's/"[^"]*"/ /g' -e "s/'[^']*'/ /g" -e 's/`[^`]*`/ /g' \
		-e 's/\xc2\xab.*\xc2\xbb/ /')
	cyr=$(printf '%s' "$bare" | LC_ALL=C tr -dc '\320-\323' | wc -c | tr -d '[:space:]')
	lat=$(printf '%s' "$bare" | LC_ALL=C tr -dc 'A-Za-z' | wc -c | tr -d '[:space:]')
	if [ "$((cyr + lat))" -eq 0 ]; then
		echo 0
	else
		echo "$((cyr * 100 / (cyr + lat)))"
	fi
}

# High for an all-Cyrillic subject, zero for the word quoted or in guillemets, low for it
# named among English words. Octal escapes keep this file pure ASCII.
gv_prove_subject() {
	word=$(printf '\320\224\320\276\320\261\320\260\320\262\320\270\320\273')
	guil_open=$(printf '\302\253')
	guil_close=$(printf '\302\273')
	r1=$(gv_cyr_share "$word")
	r2=$(gv_cyr_share "Fix the \"$word\" label in the call window")
	r3=$(gv_cyr_share "Fix the call window label and rename the button to $word")
	r4=$(gv_cyr_share "$guil_open$word $word$guil_close means: decide")
	if [ "$r1" -le "$gv_cyr_max" ] || [ "$r2" -ne 0 ] || [ "$r3" -gt "$gv_cyr_max" ] || [ "$r4" -ne 0 ]; then
		echo "$1: the subject language check is broken -- it scored $r1/$r2/$r3/$r4 percent" >&2
		echo "where high/0/low/0 were expected, so it is refusing rather than passing." >&2
		echo "Fix .githooks/_paths.sh." >&2
		exit 1
	fi
}

# Conventional Commits 1.0.0. A type is added here and nowhere else.
gv_types='build|chore|ci|docs|feat|fix|perf|refactor|revert|style|test'

# Two patterns so the refusal can tell "no type at all" from "not a known type".
gv_conv_shape='^[A-Za-z]+(\([^)]*\))?!?: .'
gv_conv_full="^($gv_types)(\([^)]*\))?!?: ."

gv_prove_conv() {
	good='feat(pipeline): stream the first frame before the audio ends'
	bang='refactor!: read the vendor root from the environment'
	notype='make the call window work again'
	unknown='feet: add a voice'
	ok=$(printf '%s\n%s\n' "$good" "$bang" | grep -cE "$gv_conv_full" || true)
	shaped=$(printf '%s\n' "$unknown" | grep -cE "$gv_conv_shape" || true)
	full=$(printf '%s\n%s\n' "$notype" "$unknown" | grep -cE "$gv_conv_full" || true)
	if [ "$ok" != "2" ] || [ "$shaped" != "1" ] || [ "$full" != "0" ]; then
		echo "$1: the commit-format check is broken -- it scored $ok/$shaped/$full where" >&2
		echo "2/1/0 was expected, so it is refusing rather than passing." >&2
		echo "Fix .githooks/_paths.sh." >&2
		exit 1
	fi
}

gv_advice() {
	echo >&2
	echo "A path that exists on one machine belongs in an argument, an environment variable or" >&2
	echo "the git-ignored .env -- never in a published file. In a record or data it is written" >&2
	echo "as its placeholder (<REPO>, <MODELS>, <HOME>, ...: .githooks/README.md lists them);" >&2
	echo "a path inside this repository is written relative." >&2
	echo "A placeholder passes: the patterns all demand a real name after the prefix." >&2
	echo "--no-verify skips this if certain." >&2
}
