#!/system/bin/sh
# OxyFX WebUI helper:
#   hide <token>...          hide effects (QQ r/u, 番茄 fq:*, 自研 p:*)
#   unhide <token>...        unhide effects (all sources)
#   apply <hidden...> [-- <favorites...>]  replace hidden / favorites config
#   clearhide                unhide everything
#   sync                     rebuild webroot/qqlist.tsv from index.tsv
MODDIR=${MODDIR:-/data/adb/modules/oxyfx}
QQ="$MODDIR/system/vendor/lib64/soundfx/qq"
IDX="$QQ/index.tsv"
LIST="$MODDIR/webroot/qqlist.tsv"
DATA=${OXYFX_DATA:-/data/adb/oxyfx}
HIDE="$DATA/hidden.conf"
FAV="$DATA/favorites.conf"
mkdir -p "$MODDIR/work" 2>/dev/null
mkdir -p "$DATA" 2>/dev/null
[ -f "$HIDE" ] || touch "$HIDE" 2>/dev/null
[ -f "$FAV" ] || touch "$FAV" 2>/dev/null

write_web(){
    mkdir -p "$MODDIR/webroot" 2>/dev/null
    cp -f "$IDX" "$LIST" 2>/dev/null
}

hidden_csv(){
    awk 'BEGIN{printf ""} {gsub(/\r/,""); if($0=="") next; if(n++) printf ","; printf "%s",$0}' "$HIDE" 2>/dev/null
}
fav_csv(){
    awk 'BEGIN{printf ""} {gsub(/\r/,""); if($0=="") next; if(n++) printf ","; printf "%s",$0}' "$FAV" 2>/dev/null
}
# WebUI 的 ksu 执行桥可能只保留 stdout 的最后一行；所有状态都放在最后一行。
print_state(){
    _h=$(hidden_csv)
    _f=$(fav_csv)
    printf 'HIDDEN=%s FAVORITES=%s\n' "$_h" "$_f"
}
result_line(){
    _ok="$1"
    _h=$(hidden_csv)
    _f=$(fav_csv)
    printf '%s HIDDEN=%s FAVORITES=%s\n' "$_ok" "$_h" "$_f"
}

# 接受三类编号：
#   QQ 银河音效: r123 / u4567（最多 6 位数字）
#   番茄音乐:    fq:smart 这类 fq:<小写字母数字下划线>
#   自研调音:    p:vocal 这类 p:<小写字母数字>
is_valid_token(){
    case "$1" in
        r*|u*)
            _d=${1#?}
            case "$_d" in ''|*[!0-9]*) return 1 ;; esac
            [ ${#_d} -le 6 ] || return 1
            return 0
            ;;
        fq:*)
            _d=${1#fq:}
            case "$_d" in ''|*[!a-z0-9_]*) return 1 ;; esac
            [ ${#_d} -le 64 ] || return 1
            return 0
            ;;
        p:*)
            _d=${1#p:}
            case "$_d" in ''|*[!a-z0-9]*) return 1 ;; esac
            [ ${#_d} -le 64 ] || return 1
            return 0
            ;;
    esac
    return 1
}

collect_tokens(){
    _out=$1; shift
    : > "$_out"
    for _tok in "$@"; do
        is_valid_token "$_tok" || continue
        printf '%s\n' "$_tok" >> "$_out"
    done
    [ -s "$_out" ]
}

# 过滤出当前真实存在的 token：QQ 必须在 index.tsv 中；fq:/p: 校验语法（前端会按真实列表再校验）
filter_tokens(){
    _in=$1; _out=$2
    : > "$_out"
    awk -v idx="$IDX" -v tf="$_in" -v vf="$_out" '
        BEGIN{
            while((getline l < idx)>0){
                split(l, a, "\t")
                if(a[1]!="") qq[a[1]]=1
            }
            while((getline t < tf)>0){
                gsub(/\r/, "", t)
                if(t=="") continue
                if((t in qq) || t ~ /^fq:[a-z0-9_]+$/ || t ~ /^p:[a-z0-9]+$/){
                    if(!(t in seen)){ seen[t]=1; print t > vf }
                }
            }
            close(vf)
        }' /dev/null 2>/dev/null
}

cmd_hide(){
    _mode=$1; shift
    [ $# -gt 0 ] || { echo "ERR no tokens"; exit 1; }
    TOK="$MODDIR/work/.tok.$$"
    VALID="$MODDIR/work/.vt.$$"
    collect_tokens "$TOK" "$@" || { rm -f "$TOK"; echo "ERR no valid token"; exit 1; }
    filter_tokens "$TOK" "$VALID"
    if [ ! -s "$VALID" ]; then rm -f "$TOK" "$VALID"; echo "ERR no valid token"; exit 1; fi
    TMP="$HIDE.tmp.$$"
    if ! awk -v tf="$VALID" -v mode="$_mode" '
        BEGIN{
            while((getline t < tf)>0){
                gsub(/\r/, "", t)
                if(t!="" && !(t in want)){ want[t]=1; n++; order[n]=t }
            }
            close(tf)
        }
        {
            line=$0; gsub(/\r/, "", line)
            if(line=="") next
            if(line in seen) next
            if(mode=="unhide" && (line in want)){ seen[line]=1; next }
            seen[line]=1; have[line]=1; print line
        }
        END{
            if(mode=="hide"){
                for(i=1;i<=n;i++){
                    t=order[i]
                    if(!(t in have)){ have[t]=1; print t }
                }
            }
        }
    ' "$HIDE" > "$TMP" 2>/dev/null; then
        rm -f "$TMP" "$TOK" "$VALID" 2>/dev/null
        echo "ERR write hidden"
        exit 1
    fi
    mv -f "$TMP" "$HIDE" 2>/dev/null
    rm -f "$TOK" "$VALID" 2>/dev/null
    tot=$(wc -l < "$HIDE" 2>/dev/null | tr -d ' ')
    result_line "OK $_mode ${tot:-0}"
}

cmd_fav(){
    _mode=$1; shift
    [ $# -gt 0 ] || { echo "ERR no tokens"; exit 1; }
    TOK="$MODDIR/work/.tok.$$"
    VALID="$MODDIR/work/.vt.$$"
    collect_tokens "$TOK" "$@" || { rm -f "$TOK"; echo "ERR no valid token"; exit 1; }
    filter_tokens "$TOK" "$VALID"
    if [ ! -s "$VALID" ]; then rm -f "$TOK" "$VALID"; echo "ERR no valid token"; exit 1; fi
    TMP="$FAV.tmp.$$"
    if ! awk -v tf="$VALID" -v mode="$_mode" '
        BEGIN{
            while((getline t < tf)>0){
                gsub(/\r/, "", t)
                if(t!="" && !(t in want)){ want[t]=1; n++; order[n]=t }
            }
            close(tf)
        }
        {
            line=$0; gsub(/\r/, "", line)
            if(line=="") next
            if(line in seen) next
            if(mode=="unfav" && (line in want)){ seen[line]=1; next }
            seen[line]=1; have[line]=1; print line
        }
        END{
            if(mode=="fav"){
                for(i=1;i<=n;i++){
                    t=order[i]
                    if(!(t in have)){ have[t]=1; print t }
                }
            }
        }
    ' "$FAV" > "$TMP" 2>/dev/null; then
        rm -f "$TMP" "$TOK" "$VALID" 2>/dev/null
        echo "ERR write favorites"
        exit 1
    fi
    mv -f "$TMP" "$FAV" 2>/dev/null
    rm -f "$TOK" "$VALID" 2>/dev/null
    tot=$(wc -l < "$FAV" 2>/dev/null | tr -d ' ')
    result_line "OK $_mode ${tot:-0}"
}

cmd_apply(){
    HT="$MODDIR/work/.ht.$$"
    FT="$MODDIR/work/.ft.$$"
    : > "$HT"; : > "$FT"
    FULL=0; SIDE=0
    for _a in "$@"; do
        if [ "$_a" = "--" ]; then FULL=1; SIDE=1; continue; fi
        if [ "$SIDE" = 0 ]; then printf '%s\n' "$_a" >> "$HT"; else printf '%s\n' "$_a" >> "$FT"; fi
    done
    VALH="$MODDIR/work/.vh.$$"
    VALF="$MODDIR/work/.vf.$$"
    filter_tokens "$HT" "$VALH"
    filter_tokens "$FT" "$VALF"
    nh=$(wc -l < "$VALH" 2>/dev/null | tr -d ' ')
    nf=$(wc -l < "$VALF" 2>/dev/null | tr -d ' ')
    if [ "$FULL" = 1 ]; then
        if [ "${nh:-0}" -le 0 ] && [ "${nf:-0}" -le 0 ]; then
            rm -f "$VALH" "$VALF" "$HT" "$FT" 2>/dev/null
            echo "ERR no valid token"; exit 1
        fi
        mv -f "$VALH" "$HIDE" 2>/dev/null
        mv -f "$VALF" "$FAV" 2>/dev/null
        rm -f "$HT" "$FT" 2>/dev/null
        result_line "OK apply $(( ${nh:-0} + ${nf:-0} ))"
    else
        # legacy hidden-only config: preserve favorites
        if [ "${nh:-0}" -le 0 ]; then
            rm -f "$VALH" "$VALF" "$HT" "$FT" 2>/dev/null
            echo "ERR no valid token"; exit 1
        fi
        mv -f "$VALH" "$HIDE" 2>/dev/null
        rm -f "$VALF" "$HT" "$FT" 2>/dev/null
        result_line "OK apply ${nh:-0}"
    fi
}

case "$1" in
hide|unhide)
    _cmd=$1
    shift
    cmd_hide "$_cmd" "$@"
    ;;
fav|unfav)
    _cmd=$1
    shift
    cmd_fav "$_cmd" "$@"
    ;;
apply)
    shift
    cmd_apply "$@"
    ;;
clearhide)
    : > "$HIDE" 2>/dev/null
    result_line "OK clear 0"
    ;;
state)
    print_state
    ;;
sync)
    write_web
    echo "OK sync"
    ;;
*)
    echo "ERR bad command"
    exit 1
    ;;
esac
