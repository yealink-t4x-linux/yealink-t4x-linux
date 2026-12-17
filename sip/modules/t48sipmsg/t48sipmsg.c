/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * t48sipmsg: SIP accounts that belong to an app, and SIP requests outside
 * calls for them, for the shell to offer apps.
 *
 *  - An app's account lives only while the app runs: the shell adds it
 *    when the app asks and clears the app's accounts when it ends, which
 *    unregisters them. Each is marked ;t48app=APPID, so they are told
 *    apart from the owner's accounts, and one app's from another's.
 *  - A NOTIFY outside any dialog to one of them (a server telling its
 *    terminals something, with no subscription) is answered 200 here and
 *    passed on as an event: baresip would refuse it (481). It comes in
 *    through uag_set_notify_handler (sip/patches/baresip-0004).
 *    NOTIFYs to the owner's accounts, and those in a dialog, go on as
 *    before.
 *  - An app's account can send a request outside a dialog (NOTIFY,
 *    MESSAGE, INFO, OPTIONS, PUBLISH), authenticated as the account; the
 *    final answer comes back as an event.
 *  - An app's call goes from its account, with headers of the app's in
 *    the INVITE if it asks.
 *
 * Commands:
 *   sipacct_add APPID LINE     LINE as in baresip's accounts file; answers
 *                              the account's address of record
 *   sipacct_del AOR            one of an app's accounts
 *   sipacct_clear [APPID]      all of the app's accounts; without APPID,
 *                              every app's
 *   sipacct_list [APPID]       one line each: AOR and whether registered
 *   sipreq TOKEN AOR METHOD URI, a newline, header lines, an empty line,
 *                              and the body
 *   sipdial AOR URI, a newline, header lines (none, or up to 8)
 *                              a call from the account, those headers in
 *                              its INVITE; answers the call's id
 * Events, MODULE with param "t48sipmsg,WHAT,...":
 *   notify,AOR,EVENT,CONTENT-TYPE,BODY      (the body last: it may hold
 *                                            commas and newlines)
 *   response,TOKEN,CODE,REASON              (CODE 0: not sent, REASON why)
 *   toolarge,AOR,EVENT                      (a NOTIFY too big to pass on)
 */
#include <stdarg.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <re.h>
#include <baresip.h>

enum {
	BODY_MAX = 3072,        /* what fits in a baresip event, with the rest */
	REQ_MAX = 8192,
};

static const char *const methods[] = {
	"NOTIFY", "MESSAGE", "INFO", "OPTIONS", "PUBLISH"
};


static bool app_id_ok(const struct pl *id)
{
	size_t i;

	if (!id->l || id->l > 64)
		return false;
	for (i = 0; i < id->l; i++) {
		char c = id->p[i];

		if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
		      c == '.' || c == '-' || c == '_'))
			return false;
	}
	return true;
}


/* The app an account belongs to, or false for the owner's */
static bool app_of(const struct ua *ua, struct pl *id)
{
	struct sip_addr *laddr;

	if (!ua)
		return false;
	laddr = account_laddr(ua_account(ua));
	return laddr && !msg_param_decode(&laddr->params, "t48app", id);
}


static struct ua *app_ua(const char *aor)
{
	struct ua *ua = uag_find_aor(aor);
	struct pl id;

	return app_of(ua, &id) ? ua : NULL;
}


/* A command refused: the answer says why, and is not ok (t48ctrl takes
 * the command's error as the answer's) */
static int refuse(struct re_printf *pf, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	(void)re_vhprintf(fmt, ap, pf->vph, pf->arg);
	va_end(ap);
	return EINVAL;
}


/* Incoming NOTIFY */

static bool notify_handler(const struct sip_msg *msg, void *arg)
{
	const struct sip_hdr *ev, *ct;
	const char *aor;
	struct ua *ua;
	struct pl id;
	size_t len;
	(void)arg;

	/* in a dialog: a subscription's, baresip's business */
	if (pl_isset(&msg->to.tag))
		return false;

	ua = uag_find_msg(msg);
	if (!app_of(ua, &id))
		return false;

	if (!ua_req_check_origin(ua, msg)) {
		(void)sip_treply(NULL, uag_sip(), msg, 403, "Forbidden");
		return true;
	}

	ev = sip_msg_hdr(msg, SIP_HDR_EVENT);
	if (!ev) {
		(void)sip_treply(NULL, uag_sip(), msg, 489, "Bad Event");
		return true;
	}
	ct = sip_msg_hdr(msg, SIP_HDR_CONTENT_TYPE);
	aor = account_aor(ua_account(ua));
	len = mbuf_get_left(msg->mb);

	(void)sip_treply(NULL, uag_sip(), msg, 200, "OK");

	if (len > BODY_MAX) {
		warning("t48sipmsg: %s: NOTIFY %r of %zu bytes, too big to "
			"pass on\n", aor, &ev->val, len);
		module_event("t48sipmsg", "toolarge", ua, NULL, "%s,%r", aor,
			     &ev->val);
		return true;
	}

	module_event("t48sipmsg", "notify", ua, NULL, "%s,%r,%r,%b", aor,
		     &ev->val, ct ? &ct->val : &pl_null,
		     mbuf_buf(msg->mb), len);
	return true;
}


/* Outgoing requests */

struct req {
	char token[33];
};


static void resp_handler(int err, const struct sip_msg *msg, void *arg)
{
	struct req *r = arg;

	if (err || !msg)
		module_event("t48sipmsg", "response", NULL, NULL, "%s,0,%m",
			     r->token, err ? err : EPROTO);
	else
		module_event("t48sipmsg", "response", NULL, NULL, "%s,%u,%r",
			     r->token, msg->scode, &msg->reason);
	mem_deref(r);
}


static int cmd_req(struct re_printf *pf, void *arg)
{
	const struct cmd_arg *carg = arg;
	struct pl tok, aor, met, uri, rest, hdrs, body;
	char aors[256], mets[16], uris[512];
	struct mbuf *mb = NULL;
	const char *p, *nl, *e;
	struct ua *ua;
	struct req *r;
	bool known = false;
	size_t i;
	int err;

	if (!carg->prm)
		goto usage;
	nl = strchr(carg->prm, '\n');
	if (re_regex(carg->prm, nl ? (size_t)(nl - carg->prm) :
		     strlen(carg->prm), "[^ ]+ [^ ]+ [A-Z]+ [^ \r]+",
		     &tok, &aor, &met, &uri) || tok.l > 32)
		goto usage;
	for (i = 0; i < tok.l; i++)
		if (!isalnum((unsigned char)tok.p[i]) && tok.p[i] != '-' &&
		    tok.p[i] != '_')
			goto usage;

	pl_strcpy(&aor, aors, sizeof(aors));
	pl_strcpy(&met, mets, sizeof(mets));
	pl_strcpy(&uri, uris, sizeof(uris));
	for (i = 0; i < RE_ARRAY_SIZE(methods); i++)
		known |= !strcmp(mets, methods[i]);
	if (!known)
		return refuse(pf, "method %s not allowed", mets);
	ua = app_ua(aors);
	if (!ua)
		return refuse(pf, "no app account %s", aors);

	/* header lines, then an empty line, then the body */
	rest.p = nl ? nl + 1 : "";
	rest.l = strlen(rest.p);
	hdrs = rest;
	body = pl_null;
	for (p = rest.p; (e = strchr(p, '\n')) != NULL; p = e + 1) {
		size_t l = (size_t)(e - p);

		if (l == 0 || (l == 1 && p[0] == '\r')) {
			hdrs.l = (size_t)(p - rest.p);
			body.p = e + 1;
			body.l = strlen(body.p);
			break;
		}
	}
	if (hdrs.l + body.l > REQ_MAX)
		return refuse(pf, "too big");

	/* each header line ends CRLF, whatever it came with; no
	 * Content-Length of the app's, ours is right, and in a NOTIFY no
	 * Contact of its own: baresip writes it (sip/patches/baresip-0006) */
	mb = mbuf_alloc(hdrs.l + body.l + 64);
	if (!mb)
		return ENOMEM;
	for (p = hdrs.p; p < hdrs.p + hdrs.l; p = e + 1) {
		size_t l;

		e = memchr(p, '\n', hdrs.p + hdrs.l - p);
		if (!e)
			e = hdrs.p + hdrs.l;
		l = (size_t)(e - p);
		if (l && p[l - 1] == '\r')
			l--;
		if (l && !(l >= 15 && !strncasecmp(p, "Content-Length:", 15)) &&
		    !(!strcmp(mets, "NOTIFY") && l >= 8 &&
		      !strncasecmp(p, "Contact:", 8)))
			(void)mbuf_printf(mb, "%b\r\n", p, l);
	}
	(void)mbuf_printf(mb, "Content-Length: %zu\r\n\r\n%r", body.l, &body);

	r = mem_zalloc(sizeof(*r), NULL);
	if (!r) {
		mem_deref(mb);
		return ENOMEM;
	}
	pl_strcpy(&tok, r->token, sizeof(r->token));

	err = sip_req_send(ua, mets, uris, resp_handler, r, "%b",
			   mb->buf, mb->end);
	mem_deref(mb);
	if (err) {
		mem_deref(r);
		return refuse(pf, "cannot send: %m", err);
	}
	return 0;

 usage:
	return refuse(pf, "usage: sipreq TOKEN AOR METHOD URI\\n"
		      "HEADERS\\n\\nBODY");
}


/* Headers the INVITE has already, or whose own they are: not an app's */
static const char *const own_hdrs[] = {
	"Via", "From", "To", "Call-ID", "CSeq", "Contact", "Max-Forwards",
	"Route", "Record-Route", "Content-Type", "Content-Length",
	"Content-Disposition", "Allow", "Supported", "Require",
	"Authorization", "Proxy-Authorization", "User-Agent", "Session-Expires",
	"Min-SE", "Expires", "Event",
};


/* sipdial AOR URI, a newline, then header lines: an app's call, from its
 * account, with these headers in its INVITE (and that INVITE only). Added
 * to the account's custom headers for the dial, as the menu's dial does
 * for auto-answer, and taken off again: the call keeps its own copy. */
static int cmd_dial(struct re_printf *pf, void *arg)
{
	const struct cmd_arg *carg = arg;
	struct pl aor, uri, names[8];
	char aors[256], *uris = NULL, *uric = NULL;
	const char *p, *e, *nl;
	unsigned n = 0, i;
	struct call *call = NULL;
	struct ua *ua;
	int err = 0;

	if (!carg->prm)
		goto usage;
	nl = strchr(carg->prm, '\n');
	if (re_regex(carg->prm, nl ? (size_t)(nl - carg->prm) :
		     strlen(carg->prm), "[^ ]+ [^ \r]+", &aor, &uri))
		goto usage;
	pl_strcpy(&aor, aors, sizeof(aors));
	ua = app_ua(aors);
	if (!ua)
		return refuse(pf, "no app account %s", aors);
	/* an app's account has no headers of its own: none left over */
	if (!list_isempty(account_custom_hdrs(ua_account(ua))))
		return refuse(pf, "the account has headers already");

	for (p = nl ? nl + 1 : ""; *p; p = *e ? e + 1 : e) {
		struct pl line, name, val;

		e = strchr(p, '\n');
		if (!e)
			e = p + strlen(p);
		line.p = p;
		line.l = (size_t)(e - p);
		if (line.l && p[line.l - 1] == '\r')
			line.l--;
		if (!line.l)
			continue;
		if (re_regex(line.p, line.l, "[^: \t]+:[ \t]*[~]*",
			     &name, NULL, &val) || !pl_isset(&val)) {
			err = refuse(pf, "not a header: %r", &line);
			goto out;
		}
		for (i = 0; i < RE_ARRAY_SIZE(own_hdrs); i++) {
			if (!pl_strcasecmp(&name, own_hdrs[i])) {
				err = refuse(pf, "not an app's header: %r",
					     &name);
				goto out;
			}
		}
		if (n == RE_ARRAY_SIZE(names)) {
			err = refuse(pf, "too many headers");
			goto out;
		}
		err = ua_add_custom_hdr(ua, &name, &val);
		if (err)
			goto out;
		names[n++] = name;
	}

	err = pl_strdup(&uris, &uri);
	if (!err)
		err = account_uri_complete_strdup(ua_account(ua), &uric, &uri);
	if (!err)
		err = ua_connect(ua, &call, NULL, uric, VIDMODE_OFF);
	if (err)
		(void)re_hprintf(pf, "cannot call %s: %m", uris, err);
	else
		(void)re_hprintf(pf, "%s", call_id(call));

 out:
	for (i = 0; i < n; i++)
		(void)ua_rm_custom_hdr(ua, &names[i]);
	mem_deref(uris);
	mem_deref(uric);
	return err;

 usage:
	return refuse(pf, "usage: sipdial AOR URI\\nHEADERS");
}


/* Accounts */

static int cmd_add(struct re_printf *pf, void *arg)
{
	const struct cmd_arg *carg = arg;
	struct pl id, line;
	char *buf = NULL;
	struct ua *ua = NULL;
	struct le *le;
	const char *aor;
	unsigned same = 0;
	int err;

	if (!carg->prm || re_regex(carg->prm, strlen(carg->prm),
				   "[^ ]+ [~]+", &id, &line))
		return refuse(pf, "usage: sipacct_add APPID LINE");
	if (!app_id_ok(&id))
		return refuse(pf, "not an app id: %r", &id);
	if (pl_strstr(&line, "t48app") || memchr(line.p, '\n', line.l))
		return refuse(pf, "not an account line");

	err = re_sdprintf(&buf, "%r;t48app=%r", &line, &id);
	if (err)
		return err;
	err = ua_alloc(&ua, buf);
	mem_deref(buf);
	if (err)
		return refuse(pf, "not an account: %m", err);

	/* an address of record that is already in use is refused: the
	 * owner's account, or the app's own twice */
	aor = account_aor(ua_account(ua));
	for (le = list_head(uag_list()); le; le = le->next)
		same += !str_casecmp(account_aor(ua_account(le->data)), aor);
	if (same > 1) {
		(void)re_hprintf(pf, "already an account: %s", aor);
		(void)ua_destroy(ua);
		return EEXIST;
	}

	if (account_regint(ua_account(ua)))
		(void)ua_register(ua);
	info("t48sipmsg: %r: account %s\n", &id, aor);
	return re_hprintf(pf, "%s", aor);
}


static int cmd_del(struct re_printf *pf, void *arg)
{
	const struct cmd_arg *carg = arg;
	struct ua *ua;

	ua = carg->prm ? app_ua(carg->prm) : NULL;
	if (!ua)
		return refuse(pf, "no app account %s",
			      carg->prm ? carg->prm : "");
	info("t48sipmsg: account %s removed\n", carg->prm);
	(void)ua_destroy(ua);
	return 0;
}


static int cmd_clear(struct re_printf *pf, void *arg)
{
	const struct cmd_arg *carg = arg;
	const char *app = str_isset(carg->prm) ? carg->prm : NULL;
	struct pl id;
	struct ua *ua;
	unsigned n = 0;

	if (app) {
		pl_set_str(&id, app);
		if (!app_id_ok(&id))
			return refuse(pf, "not an app id: %s", app);
	}

	/* no APPID: every app's, as when the shell starts again */
	while ((ua = uag_find_param("t48app", app)) != NULL) {
		(void)ua_destroy(ua);
		n++;
	}
	if (n)
		info("t48sipmsg: %s: %u account(s) removed\n",
		     app ? app : "every app", n);
	return 0;
}


static int cmd_list(struct re_printf *pf, void *arg)
{
	const struct cmd_arg *carg = arg;
	struct le *le;
	struct pl id;
	int err = 0;

	for (le = list_head(uag_list()); le; le = le->next) {
		struct ua *ua = le->data;

		if (!app_of(ua, &id) || (str_isset(carg->prm) &&
					  pl_strcmp(&id, carg->prm)))
			continue;
		err |= re_hprintf(pf, "%s %s\n", account_aor(ua_account(ua)),
				  ua_isregistered(ua) ? "registered" :
				  "unregistered");
	}
	return err;
}


static const struct cmd cmdv[] = {
	{"sipacct_add",   0, CMD_PRM, "App account: add APPID LINE",  cmd_add},
	{"sipacct_del",   0, CMD_PRM, "App account: remove AOR",      cmd_del},
	{"sipacct_clear", 0, CMD_PRM, "App accounts: remove APPID's",
	 cmd_clear},
	{"sipacct_list",  0, CMD_PRM, "App accounts: list [APPID]",   cmd_list},
	{"sipreq",        0, CMD_PRM, "App account: send a request",  cmd_req},
	{"sipdial",       0, CMD_PRM, "App account: call out",        cmd_dial},
};


static int module_init(void)
{
	int err = cmd_register(baresip_commands(), cmdv, RE_ARRAY_SIZE(cmdv));

	if (!err)
		uag_set_notify_handler(notify_handler, NULL);
	return err;
}


static int module_close(void)
{
	struct le *le;
	struct pl id;

	uag_set_notify_handler(NULL, NULL);
	cmd_unregister(baresip_commands(), cmdv);

	/* the apps' accounts go with the module */
	for (le = list_head(uag_list()); le; ) {
		struct ua *ua = le->data;

		le = le->next;
		if (app_of(ua, &id))
			(void)ua_destroy(ua);
	}
	return 0;
}


const struct mod_export DECL_EXPORTS(t48sipmsg) = {
	"t48sipmsg",
	"application",
	module_init,
	module_close
};
