// Cloudflare Pages Functions middleware for the private staging deployment.
// Username and password are stored as Pages secrets STAGING_USER / STAGING_TOKEN.
export async function onRequest({ request, env, next }) {
  const supplied = request.headers.get("Authorization") || "";
  const challenge = { "WWW-Authenticate": 'Basic realm="JTS GO Staging", charset="UTF-8"' };

  if (!supplied.startsWith("Basic ")) {
    return new Response("Authentication required", { status: 401, headers: challenge });
  }

  let user = "";
  let token = "";
  try {
    const decoded = atob(supplied.slice(6));
    const split = decoded.indexOf(":");
    if (split < 0) throw new Error("malformed authorization header");
    user = decoded.slice(0, split);
    token = decoded.slice(split + 1);
  } catch (_) {
    return new Response("Malformed authorization header", { status: 400, headers: challenge });
  }

  if (user !== env.STAGING_USER || token !== env.STAGING_TOKEN) {
    return new Response("Unauthorized", { status: 401, headers: challenge });
  }

  return next();
}
