# BigTermCLI shell setup: your normal ~/.bashrc, plus command history that is
# saved after every command (kept when you quit, end the session or reboot).
# Settings come from DisplayMOD: HISTORY, HIST_SIZE, HIST_DUPS.
# shellcheck disable=SC1091
[ -f "$HOME/.bashrc" ] && . "$HOME/.bashrc"

__dm_conf() { sed -n "s/^$1=//p" /etc/displaymod/displaymod.conf /etc/displaymod.conf 2>/dev/null | head -n 1; }
__dm_dir="$HOME/.local/share/displaymod"
__dm_clear="$__dm_dir/bigterm_history.clear"
__dm_reload="$__dm_dir/bigterm_history.reload"
mkdir -p "$__dm_dir"

HISTSIZE=$(__dm_conf HIST_SIZE); HISTSIZE=${HISTSIZE:-1000}
HISTFILESIZE=$HISTSIZE
if [ "$(__dm_conf HIST_DUPS)" = 1 ]; then HISTCONTROL=ignoreboth:erasedups; else HISTCONTROL=ignorespace; fi
if [ "$(__dm_conf HISTORY)" = 0 ]; then
  unset HISTFILE
else
  HISTFILE="$__dm_dir/bigterm_history"
  shopt -s histappend
fi

# After each command: honor a "clear history" request from DisplayMOD, save,
# and reload the file if DisplayMOD deleted a command from it.
__dm_history() {
  if [ -e "$__dm_clear" ]; then history -c; rm -f "$__dm_clear"; fi
  [ -n "$HISTFILE" ] && history -a
  if [ -e "$__dm_reload" ]; then
    rm -f "$__dm_reload"
    [ -n "$HISTFILE" ] && { history -c; history -r; }
  fi
}
PROMPT_COMMAND="__dm_history${PROMPT_COMMAND:+; $PROMPT_COMMAND}"
# Mark the prompt (OSC 133) so u / i in scroll mode jump between prompts
case "$PS1" in *']133;'*) ;; *) PS1='\[\e]133;A\a\]'"$PS1" ;; esac

# ls lays out its columns for the width you see: with Text wrap off (or a
# magnified grid) the terminal is wider than the screen. "function" keeps a
# ~/.bashrc alias for ls (--color=auto) from getting in the way.
function ls {
  local w=
  [ -t 1 ] && [ -n "$TMUX" ] &&
    w=$(tmux display -p '#{?#{e|<:#{client_width},#{window_width}},#{client_width},}' 2>/dev/null)
  if [ -n "$w" ]; then command ls -w "$w" "$@"; else command ls "$@"; fi
}
