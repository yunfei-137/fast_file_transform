package local.lantransfer.client;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.ConnectivityManager;
import android.net.NetworkCapabilities;
import android.net.Uri;
import android.net.wifi.WifiManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.provider.DocumentsContract;
import android.provider.Settings;
import android.text.InputType;
import android.view.WindowInsets;
import android.view.DragEvent;
import android.webkit.CookieManager;
import android.webkit.ValueCallback;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceError;
import android.webkit.WebResourceRequest;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.DatagramPacket;
import java.net.InetSocketAddress;
import java.net.MulticastSocket;
import java.net.NetworkInterface;
import java.net.SocketTimeoutException;
import java.net.URI;
import java.net.URL;
import java.util.ArrayList;
import java.util.TreeMap;
import java.nio.charset.StandardCharsets;

public final class TransferActivity extends Activity {
    private static final int PICK_FILES = 1;
    private static final int SAVE_FILE = 2;
    private static final int SHARE_FOLDER = 3;
    private static final String USB_HOST = "http://127.0.0.1:8765";
    private EditText address;
    private TextView status;
    private TextView hostTitle;
    private LinearLayout connectionOptions;
    private LinearLayout nearbyRows;
    private ScrollView connectionScreen;
    private WebView web;
    private String origin;
    private String hostName;
    private int connectionAttempt;
    private boolean firstProbe = true;
    private PhoneBridge bridge;
    private LinearLayout sharingControls;
    private Button shareFolder;
    private CheckBox clipboardSync;
    private String grantingHost;
    private boolean grantingWrite;
    private String pendingDownload;
    private boolean downloading;
    private ValueCallback<Uri[]> fileSelection;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private boolean offline;
    private boolean visible;
    private boolean discovering;
    private final Runnable retry = new Runnable() {
        @Override public void run() {
            if (!visible || !offline || origin == null) return;
            if (!address.hasFocus() && !discovering) probe(origin, false);
            else handler.postDelayed(this, 6500);
        }
    };

    @Override
    public void onCreate(Bundle state) {
        super.onCreate(state);
        bridge = new PhoneBridge(this);
        var screen = new LinearLayout(this);
        screen.setOrientation(LinearLayout.VERTICAL);
        screen.setBackgroundColor(Color.rgb(241, 244, 249));
        screen.setOnApplyWindowInsetsListener((view, insets) -> {
            if (android.os.Build.VERSION.SDK_INT >= 30) {
                var bars = insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
                view.setPadding(bars.left, bars.top, bars.right, bars.bottom);
            }
            return insets;
        });
        var controls = new LinearLayout(this);
        controls.setPadding(dp(12), dp(6), dp(12), 0);
        controls.setOrientation(LinearLayout.VERTICAL);
        var toolbar = new LinearLayout(this);
        toolbar.setGravity(android.view.Gravity.CENTER_VERTICAL);
        hostTitle = new TextView(this);
        hostTitle.setText("近传");
        hostTitle.setTextSize(19);
        hostTitle.setTypeface(Typeface.DEFAULT, Typeface.BOLD);
        hostTitle.setSingleLine(true);
        hostTitle.setEllipsize(android.text.TextUtils.TruncateAt.END);
        toolbar.addView(hostTitle, new LinearLayout.LayoutParams(0, -2, 1));
        var settings = new Button(this, null, android.R.attr.borderlessButtonStyle);
        settings.setText("切换电脑");
        settings.setOnClickListener(view -> {
            if (web.getVisibility() == android.view.View.VISIBLE) {
                web.setVisibility(android.view.View.GONE);
                connectionScreen.setVisibility(android.view.View.VISIBLE);
                settings.setText("返回工作区");
                return;
            }
            if ("返回工作区".contentEquals(settings.getText()) && !offline) {
                connectionScreen.setVisibility(android.view.View.GONE);
                web.setVisibility(android.view.View.VISIBLE);
                settings.setText("切换电脑");
                return;
            }
            showConnectionOptions(connectionOptions.getVisibility() != android.view.View.VISIBLE);
        });
        var nearby = new Button(this, null, android.R.attr.borderlessButtonStyle);
        nearby.setText("找附近电脑");
        nearby.setOnClickListener(view -> discover());
        var recent = new Button(this, null, android.R.attr.borderlessButtonStyle);
        recent.setText("最近连接");
        recent.setOnClickListener(view -> showRecentHosts());
        toolbar.addView(recent);
        toolbar.addView(settings);
        controls.addView(toolbar);
        connectionOptions = new LinearLayout(this);
        connectionOptions.setOrientation(LinearLayout.VERTICAL);
        var row = new LinearLayout(this);
        address = new EditText(this);
        address.setSingleLine(true);
        address.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
        address.setHint("主机地址");
        address.setContentDescription("主机地址");
        address.setText(getPreferences(MODE_PRIVATE).getString("host", USB_HOST));
        row.addView(address, new LinearLayout.LayoutParams(0, -2, 1));
        var connect = new Button(this);
        connect.setText("连接");
        connect.setOnClickListener(view -> connect());
        row.addView(connect);
        var usb = new Button(this);
        usb.setText("USB");
        usb.setOnClickListener(view -> { address.setText(USB_HOST); connect(); });
        row.addView(usb);
        connectionOptions.addView(row);
        status = new TextView(this);
        status.setText("连接 Windows 主机，USB 模式需要 ADB 反向端口。");
        status.setAccessibilityLiveRegion(android.view.View.ACCESSIBILITY_LIVE_REGION_POLITE);
        status.setPadding(0, dp(4), 0, dp(8));
        controls.addView(connectionOptions);
        controls.addView(status);
        sharingControls = new LinearLayout(this);
        shareFolder = new Button(this, null, android.R.attr.borderlessButtonStyle);
        shareFolder.setText("共享手机文件夹");
        shareFolder.setOnClickListener(view -> pickSharedFolder());
        sharingControls.addView(shareFolder, new LinearLayout.LayoutParams(0, -2, 1));
        clipboardSync = new CheckBox(this);
        clipboardSync.setText("自动同步文字和文件");
        clipboardSync.setOnClickListener(view -> {
            if (origin == null) return;
            getPreferences(MODE_PRIVATE).edit().putBoolean("clipboard:" + origin, clipboardSync.isChecked()).apply();
            bridge.sync(clipboardSync.isChecked());
        });
        sharingControls.addView(clipboardSync, new LinearLayout.LayoutParams(0, -2, 1));
        sharingControls.setVisibility(android.view.View.GONE);
        controls.addView(sharingControls);
        screen.addView(controls);
        connectionScreen = new ScrollView(this);
        var card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setPadding(dp(18), dp(17), dp(18), dp(17));
        var background = new GradientDrawable();
        background.setColor(Color.WHITE);
        background.setCornerRadius(dp(22));
        card.setBackground(background);
        var title = new TextView(this);
        title.setText("连接电脑");
        title.setTextSize(25);
        title.setTypeface(Typeface.DEFAULT, Typeface.BOLD);
        card.addView(title);
        var self = new TextView(this);
        self.setText("本机 · " + mobileName());
        self.setPadding(0, dp(7), 0, dp(13));
        card.addView(self);
        card.addView(nearby);
        nearbyRows = new LinearLayout(this);
        nearbyRows.setOrientation(LinearLayout.VERTICAL);
        card.addView(nearbyRows);
        var cardPlacement = new android.widget.FrameLayout.LayoutParams(-1, -2);
        cardPlacement.setMargins(dp(15), dp(10), dp(15), dp(12));
        connectionScreen.addView(card, cardPlacement);
        screen.addView(connectionScreen, new LinearLayout.LayoutParams(-1, 0, 1));
        web = new WebView(this);
        configureWebView();
        web.setOnDragListener((view, event) -> {
            if (event.getAction() == DragEvent.ACTION_DRAG_STARTED) return origin != null && event.getClipDescription() != null;
            if (event.getAction() != DragEvent.ACTION_DROP) return true;
            var files = event.getClipData();
            if (files == null) return false;
            boolean document = false;
            for (int index = 0; index < files.getItemCount(); index++) {
                var uri = files.getItemAt(index).getUri();
                if (uri != null && "content".equals(uri.getScheme())) { document = true; break; }
            }
            if (!document) return false;
            var permission = requestDragAndDropPermissions(event);
            String host = origin;
            web.evaluateJavascript("window.nearDropFolder ? window.nearDropFolder() : null", result -> {
                if (host == null || !host.equals(origin)) { if (permission != null) permission.release(); return; }
                String folder = null;
                try {
                    Object parsed = new org.json.JSONTokener(result).nextValue();
                    if (parsed instanceof String) folder = (String) parsed;
                } catch (Exception ignored) { }
                bridge.drop(files, folder, () -> { if (permission != null) permission.release(); });
            });
            return true;
        });
        web.setVisibility(android.view.View.GONE);
        screen.addView(web, new LinearLayout.LayoutParams(-1, 0, 1));
        setContentView(screen);
        if (state != null) {
            pendingDownload = state.getString("download");
            grantingHost = state.getString("granting-host");
            grantingWrite = state.getBoolean("granting-write");
        }
        connect();
    }

    private void configureWebView() {
        var settings = web.getSettings();
        settings.setJavaScriptEnabled(true);
        settings.setDomStorageEnabled(true);
        settings.setUserAgentString(settings.getUserAgentString() + " NearTransferDevice/" + Uri.encode(mobileName()));
        settings.setAllowFileAccess(false);
        settings.setAllowContentAccess(true);
        settings.setMixedContentMode(android.webkit.WebSettings.MIXED_CONTENT_NEVER_ALLOW);
        CookieManager.getInstance().setAcceptThirdPartyCookies(web, false);
        web.setWebViewClient(new WebViewClient() {
            @Override
            public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
                if (!sameOrigin(request.getUrl())) return true;
                if (request.isForMainFrame() && downloadRoute(request.getUrl())) {
                    chooseDownload(request.getUrl());
                    return true;
                }
                return false;
            }

            @Override
            public void onPageFinished(WebView view, String url) {
                if (!sameOrigin(Uri.parse(url))) return;
                CookieManager.getInstance().flush();
                view.evaluateJavascript("Boolean(document.getElementById('workspace'))", result -> {
                    if (!"true".equals(result) || !sameOrigin(Uri.parse(url))) return;
                    if (offline || status.getText().toString().startsWith("正在连接")) {
                        offline = false;
                        handler.removeCallbacks(retry);
                        rememberHost();
                        status.setText("");
                        status.setVisibility(android.view.View.GONE);
                        showConnectionOptions(false);
                    }
                    hostTitle.setText(hostName == null ? "近传" : hostName);
                    connectionScreen.setVisibility(android.view.View.GONE);
                    web.setVisibility(android.view.View.VISIBLE);
                    sharingControls.setVisibility(android.view.View.VISIBLE);
                });
            }

            @Override
            public void onReceivedError(WebView view, WebResourceRequest request, WebResourceError error) {
                if (request.isForMainFrame() && sameOrigin(request.getUrl())) connectionFailed();
            }

            @Override
            public void onReceivedHttpError(WebView view, WebResourceRequest request, android.webkit.WebResourceResponse response) {
                if (request.isForMainFrame() && sameOrigin(request.getUrl())) connectionFailed();
            }

        });
        web.setWebChromeClient(new WebChromeClient() {
            @Override
            public boolean onShowFileChooser(WebView view, ValueCallback<Uri[]> callback, FileChooserParams parameters) {
                if (fileSelection != null) fileSelection.onReceiveValue(null);
                fileSelection = callback;
                var picker = new Intent(Intent.ACTION_OPEN_DOCUMENT);
                picker.addCategory(Intent.CATEGORY_OPENABLE);
                picker.setType("*/*");
                picker.putExtra(Intent.EXTRA_ALLOW_MULTIPLE, parameters.getMode() == FileChooserParams.MODE_OPEN_MULTIPLE);
                try {
                    startActivityForResult(picker, PICK_FILES);
                } catch (ActivityNotFoundException error) {
                    fileSelection = null;
                    callback.onReceiveValue(null);
                    status.setText("系统文件选择器不可用。");
                }
                return true;
            }
        });
        web.setDownloadListener((url, agent, disposition, type, length) -> chooseDownload(Uri.parse(url)));
    }

    private void showConnectionOptions(boolean visible) {
        connectionOptions.setVisibility(visible ? android.view.View.VISIBLE : android.view.View.GONE);
    }

    private void discover() {
        if (discovering) return;
        discovering = true;
        connectionScreen.setVisibility(android.view.View.VISIBLE);
        web.setVisibility(android.view.View.GONE);
        nearbyRows.removeAllViews();
        status.setVisibility(android.view.View.VISIBLE);
        status.setText("正在寻找同一 Wi-Fi 内的电脑…");
        new Thread(() -> {
            var choices = new TreeMap<String, String>();
            var wifi = (WifiManager) getApplicationContext().getSystemService(WIFI_SERVICE);
            try {
                var manager = (ConnectivityManager) getSystemService(CONNECTIVITY_SERVICE);
                NetworkInterface device = null;
                for (var network : manager.getAllNetworks()) {
                    var ability = manager.getNetworkCapabilities(network);
                    var link = manager.getLinkProperties(network);
                    if (ability != null && ability.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) && link != null) {
                        device = NetworkInterface.getByName(link.getInterfaceName());
                        if (device != null) break;
                    }
                }
                if (device == null) throw new IOException("No Wi-Fi link");
                var lock = wifi.createMulticastLock("near-transfer-discovery");
                lock.acquire();
                try (var socket = new MulticastSocket(47656)) {
                    socket.setSoTimeout(700);
                    var group = new InetSocketAddress("239.255.77.77", 47656);
                    try { socket.joinGroup(group, device); }
                    catch (IOException ignored) { /* Continue listening for broadcast announcements. */ }
                    long until = android.os.SystemClock.elapsedRealtime() + 4400;
                    while (android.os.SystemClock.elapsedRealtime() < until && choices.size() < 32) {
                        var packet = new DatagramPacket(new byte[224], 224);
                        try { socket.receive(packet); }
                        catch (SocketTimeoutException ignored) { continue; }
                        var data = new String(packet.getData(), 0, packet.getLength(), StandardCharsets.UTF_8);
                        var ip = packet.getAddress().getHostAddress();
                        var fields = data.split(" ", 3);
                        if (fields.length < 2 || !(fields[0].equals("NEAR-TRANSFER/2") || fields[0].equals("NEAR-TRANSFER/1")) ||
                            !fields[1].matches("[0-9]{1,5}") || !privateAddress(ip) || ip.startsWith("127.")) continue;
                        int port = Integer.parseInt(fields[1]);
                        if (port > 0 && port <= 65535) choices.put("http://" + ip + ':' + port,
                            fields.length == 3 ? cleanName(fields[2], "附近电脑") : "附近电脑");
                    }
                } finally { lock.release(); }
            } catch (Exception ignored) { /* The address entry remains available on filtered networks. */ }
            runOnUiThread(() -> {
                discovering = false;
                if (!visible || isFinishing()) return;
                if (choices.isEmpty()) {
                    status.setText("没有找到电脑。请在 Windows 点「启动无线」，确认两端连着同一 Wi-Fi，也可以手动连接。");
                    return;
                }
                status.setText("选择一台附近的电脑");
                for (var choice : choices.entrySet()) {
                    var row = new Button(this);
                    row.setAllCaps(false);
                    row.setGravity(android.view.Gravity.START | android.view.Gravity.CENTER_VERTICAL);
                    row.setText(choice.getValue() + "\n" + choice.getKey().substring("http://".length()));
                    row.setOnClickListener(view -> { address.setText(choice.getKey()); connect(); });
                    nearbyRows.addView(row, new LinearLayout.LayoutParams(-1, -2));
                }
            });
        }, "discover-hosts").start();
    }

    private ArrayList<String> recentHosts() {
        var hosts = new ArrayList<String>();
        for (String host : getPreferences(MODE_PRIVATE).getString("recent-hosts", "").split("\n")) {
            if (!host.isEmpty()) hosts.add(host);
        }
        return hosts;
    }

    private void rememberHost() {
        var hosts = recentHosts();
        hosts.remove(origin);
        hosts.add(0, origin);
        if (hosts.size() > 8) hosts.subList(8, hosts.size()).clear();
        getPreferences(MODE_PRIVATE).edit().putString("host", origin)
            .putString("name:" + origin, hostName)
            .putString("recent-hosts", String.join("\n", hosts)).apply();
    }

    private void showRecentHosts() {
        var hosts = recentHosts();
        if (hosts.isEmpty()) {
            showConnectionOptions(true);
            status.setVisibility(android.view.View.VISIBLE);
            status.setText("连接过的电脑会出现在这里。");
            return;
        }
        var names = new String[hosts.size()];
        for (int index = 0; index < hosts.size(); ++index) {
            String host = hosts.get(index);
            String name = getPreferences(MODE_PRIVATE).getString("name:" + host, "电脑");
            names[index] = name + "  ·  " + (host.equals(USB_HOST) ? "USB" : host.substring("http://".length()));
        }
        new AlertDialog.Builder(this).setTitle("最近连接")
            .setItems(names, (dialog, index) -> { address.setText(hosts.get(index)); connect(); })
            .setNegativeButton("取消", null).show();
    }

    private void connect() {
        status.setVisibility(android.view.View.VISIBLE);
        if (downloading || pendingDownload != null && origin != null) {
            status.setText("先完成或取消当前保存操作。");
            return;
        }
        try {
            var entered = address.getText().toString().trim();
            if (!entered.contains("://")) entered = "http://" + entered;
            var uri = new URI(entered);
            int port = uri.getPort() < 0 ? 80 : uri.getPort();
            if (!"http".equals(uri.getScheme()) || !privateAddress(uri.getHost()) || port < 1 || port > 65535 ||
                uri.getRawUserInfo() != null || uri.getRawQuery() != null || uri.getRawFragment() != null ||
                !(uri.getRawPath().isEmpty() || uri.getRawPath().equals("/"))) {
                throw new IllegalArgumentException();
            }
            String next = "http://" + uri.getHost() + (port == 80 ? "" : ":" + port);
            if (!next.equals(origin)) { bridge.host(null); sharingControls.setVisibility(android.view.View.GONE); }
            origin = next;
            address.clearFocus();
            handler.removeCallbacks(retry);
            probe(origin, true);
        } catch (Exception error) {
            status.setText("请输入私人局域网 IPv4 地址和端口，例如 192.168.1.10:8765。");
        }
    }

    private String mobileName() {
        String fallback = cleanName(android.os.Build.MODEL, "Android 手机");
        try { return cleanName(Settings.Global.getString(getContentResolver(), Settings.Global.DEVICE_NAME), fallback); }
        catch (Exception error) { return fallback; }
    }

    private static String cleanName(String value, String fallback) {
        if (value == null) return fallback;
        value = value.replaceAll("[\\p{Cc}\\p{Cf}]", "").trim();
        return value.isEmpty() || value.getBytes(StandardCharsets.UTF_8).length > 120 ? fallback : value;
    }

    private void connectionFailed() {
        offline = true;
        hostTitle.setText("近传");
        web.setVisibility(android.view.View.GONE);
        sharingControls.setVisibility(android.view.View.GONE);
        bridge.host(null);
        connectionScreen.setVisibility(android.view.View.VISIBLE);
        status.setVisibility(android.view.View.VISIBLE);
        status.setText(origin != null && origin.equals(USB_HOST) ? "USB 未连接。可查找附近电脑，或确认电脑已启用 USB 连接。" :
            "暂时连不上电脑。请确认 Windows 已启动近传，并检查两端网络。可以重试或选择其他电脑。");
        handler.removeCallbacks(retry);
        if (visible) handler.postDelayed(retry, 5600);
        if (firstProbe) { firstProbe = false; discover(); }
    }

    private void probe(String target, boolean interactive) {
        if (interactive) {
            web.stopLoading();
            web.setVisibility(android.view.View.GONE);
            connectionScreen.setVisibility(android.view.View.VISIBLE);
            status.setText("正在连接电脑…");
        }
        final int attempt = ++connectionAttempt;
        new Thread(() -> {
            HttpURLConnection connection = null;
            String name = null;
            try {
                connection = (HttpURLConnection) new URL(target + "/api/host").openConnection(java.net.Proxy.NO_PROXY);
                connection.setInstanceFollowRedirects(false);
                connection.setConnectTimeout(2400);
                connection.setReadTimeout(2400);
                if (connection.getResponseCode() == 200 && "2".equals(connection.getHeaderField("X-Near-Transfer"))) {
                    try (var stream = connection.getInputStream()) {
                        byte[] data = new byte[121];
                        int size = 0;
                        while (size < data.length) {
                            int count = stream.read(data, size, data.length - size);
                            if (count < 0) break;
                            size += count;
                        }
                        if (size < data.length) name = cleanName(new String(data, 0, size, StandardCharsets.UTF_8), "电脑");
                    }
                }
            } catch (Exception ignored) {
                // Keep the native connection surface in control when the network changes.
            } finally { if (connection != null) connection.disconnect(); }
            final String result = name;
            runOnUiThread(() -> {
                if (isFinishing() || attempt != connectionAttempt || !target.equals(origin)) return;
                if (result == null) { connectionFailed(); return; }
                firstProbe = false;
                hostName = result;
                offline = false;
                hostTitle.setText(result);
                status.setText("正在连接 " + result + "…");
                configureSharing(target);
                web.loadUrl(target + "/");
            });
        }, "connect-host").start();
    }

    private void configureSharing(String target) {
        var preferences = getPreferences(MODE_PRIVATE);
        String stored = preferences.getString("folder:" + target, null);
        boolean writable = preferences.getBoolean("folder-write:" + target, false);
        bridge.folder(stored == null ? null : Uri.parse(stored), writable);
        shareFolder.setText(stored == null ? "共享手机文件夹" : writable ? "手机目录 · 可导入" : "手机目录 · 只读");
        boolean automatic = preferences.getBoolean("clipboard:" + target, false);
        clipboardSync.setChecked(automatic);
        bridge.sync(automatic);
        bridge.host(target);
    }

    private void pickSharedFolder() {
        if (origin == null) return;
        String target = origin;
        java.util.function.Consumer<Boolean> chooser = writable -> {
            grantingHost = target;
            grantingWrite = writable;
            var intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
            intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION | Intent.FLAG_GRANT_PREFIX_URI_PERMISSION);
            if (writable) intent.addFlags(Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
            try { startActivityForResult(intent, SHARE_FOLDER); }
            catch (ActivityNotFoundException error) { grantingHost = null; showShareNotice("系统目录选择器不可用。"); }
        };
        Runnable access = () -> new AlertDialog.Builder(this).setTitle("选择电脑的访问权限")
            .setMessage("允许新增时，电脑可向所选手机文件夹导入文件。同名文件会保留。")
            .setPositiveButton("浏览并导入", (dialog, which) -> chooser.accept(true))
            .setNegativeButton("仅浏览", (dialog, which) -> chooser.accept(false)).show();
        if (!getPreferences(MODE_PRIVATE).contains("folder:" + target)) { access.run(); return; }
        new AlertDialog.Builder(this).setTitle("手机共享文件夹")
            .setItems(new String[]{"更换文件夹", "停止共享"}, (dialog, index) -> {
                if (index == 0) { access.run(); return; }
                getPreferences(MODE_PRIVATE).edit().remove("folder:" + target).remove("folder-write:" + target).apply();
                if (target.equals(origin)) configureSharing(target);
            }).setNegativeButton("取消", null).show();
    }

    void showShareNotice(String message) {
        status.setText(message);
        status.setVisibility(android.view.View.VISIBLE);
    }

    private static boolean privateAddress(String host) {
        if (host == null || !host.matches("[0-9]{1,3}(\\.[0-9]{1,3}){3}")) return false;
        var octets = host.split("\\.");
        for (String octet : octets) {
            if (Integer.parseInt(octet) > 255 || (octet.length() > 1 && octet.startsWith("0"))) return false;
        }
        int first = Integer.parseInt(octets[0]);
        int second = Integer.parseInt(octets[1]);
        return first == 10 || first == 127 || first == 172 && second >= 16 && second <= 31 ||
            first == 192 && second == 168 || first == 169 && second == 254;
    }

    private boolean sameOrigin(Uri uri) {
        return origin != null && uri.toString().startsWith(origin + "/");
    }

    private static boolean downloadRoute(Uri uri) {
        return "/api/download/inbox".equals(uri.getPath()) || "/api/download/outbox".equals(uri.getPath()) ||
            "/api/download/personal".equals(uri.getPath()) || "/api/download/computer".equals(uri.getPath());
    }

    private void chooseDownload(Uri uri) {
        if (downloading || pendingDownload != null || !sameOrigin(uri) || !downloadRoute(uri)) return;
        String name = uri.getQueryParameter("name");
        if (name == null || name.isEmpty()) return;
        name = name.substring(name.lastIndexOf('/') + 1);
        status.setVisibility(android.view.View.VISIBLE);
        var picker = new Intent(Intent.ACTION_CREATE_DOCUMENT);
        picker.addCategory(Intent.CATEGORY_OPENABLE);
        picker.setType("application/octet-stream");
        picker.putExtra(Intent.EXTRA_TITLE, name);
        pendingDownload = uri.toString();
        try {
            startActivityForResult(picker, SAVE_FILE);
        } catch (ActivityNotFoundException error) {
            pendingDownload = null;
            status.setText("系统保存对话框不可用。");
        }
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == SHARE_FOLDER) {
            String target = grantingHost;
            grantingHost = null;
            if (target != null && result == RESULT_OK && data != null && data.getData() != null) {
                var selected = data.getData();
                try {
                    int write = grantingWrite ? data.getFlags() & Intent.FLAG_GRANT_WRITE_URI_PERMISSION : 0;
                    getContentResolver().takePersistableUriPermission(selected, Intent.FLAG_GRANT_READ_URI_PERMISSION | write);
                    getPreferences(MODE_PRIVATE).edit().putString("folder:" + target, selected.toString())
                        .putBoolean("folder-write:" + target, write != 0).apply();
                    if (target.equals(origin)) configureSharing(target);
                    showShareNotice("电脑可在近传中读取这个文件夹，保持应用在前台即可浏览。");
                } catch (SecurityException error) { showShareNotice("系统没有授予文件夹读取权限。"); }
            }
            return;
        }
        if (request == PICK_FILES && fileSelection != null) {
            Uri[] selected = null;
            if (result == RESULT_OK && data != null) {
                var clips = data.getClipData();
                if (clips != null) {
                    selected = new Uri[clips.getItemCount()];
                    for (int index = 0; index < selected.length; ++index) selected[index] = clips.getItemAt(index).getUri();
                } else if (data.getData() != null) {
                    selected = new Uri[]{data.getData()};
                }
            }
            if (selected != null) {
                for (Uri uri : selected) {
                    if (uri == null || !"content".equals(uri.getScheme())) { selected = null; break; }
                }
            }
            var callback = fileSelection;
            fileSelection = null;
            callback.onReceiveValue(selected);
        }
        if (request == SAVE_FILE && pendingDownload != null) {
            String url = pendingDownload;
            pendingDownload = null;
            if (result == RESULT_OK && data != null && data.getData() != null) {
                Uri destination = data.getData();
                if ("content".equals(destination.getScheme()) && sameOrigin(Uri.parse(url))) {
                    String session = CookieManager.getInstance().getCookie(url);
                    downloading = true;
                    status.setText("正在下载…");
                    new Thread(() -> save(url, session, destination), "save-transfer").start();
                }
            }
        }
    }

    private void save(String source, String session, Uri destination) {
        HttpURLConnection connection = null;
        String message = "已保存到所选位置。";
        try {
            connection = (HttpURLConnection) new URL(source).openConnection();
            connection.setInstanceFollowRedirects(false);
            connection.setConnectTimeout(12000);
            connection.setReadTimeout(15000);
            if (session != null) connection.setRequestProperty("Cookie", session);
            if (connection.getResponseCode() != 200) throw new IOException("Download rejected");
            long expected = connection.getContentLengthLong();
            if (expected < 0) throw new IOException("Missing file length");
            try (InputStream input = connection.getInputStream();
                 OutputStream output = getContentResolver().openOutputStream(destination, "w")) {
                if (output == null) throw new IOException("Cannot open the selected document");
                byte[] buffer = new byte[256 * 1024];
                long transferred = 0;
                int previous = -1;
                for (int read; (read = input.read(buffer)) != -1;) {
                    output.write(buffer, 0, read);
                    transferred += read;
                    int percent = expected == 0 ? 100 : (int) (transferred * 100.0 / expected);
                    if (percent != previous) {
                        runOnUiThread(() -> status.setText("正在下载 · " + percent + "%"));
                        previous = percent;
                    }
                }
                if (transferred != expected) throw new IOException("Incomplete download");
            }
        } catch (Exception error) {
            message = "下载失败，请检查连接、配对状态和存储位置。";
            try {
                if (!DocumentsContract.deleteDocument(getContentResolver(), destination)) message += " 请删除未完成的文件。";
            } catch (Exception ignored) {
                message += " 请删除未完成的文件。";
            }
        } finally {
            if (connection != null) connection.disconnect();
            String result = message;
            runOnUiThread(() -> { downloading = false; status.setText(result); });
        }
    }

    @Override
    protected void onSaveInstanceState(Bundle state) {
        state.putString("download", pendingDownload);
        state.putString("granting-host", grantingHost);
        state.putBoolean("granting-write", grantingWrite);
        super.onSaveInstanceState(state);
    }

    @Override
    protected void onPause() {
        super.onPause();
        visible = false;
        bridge.pause();
        handler.removeCallbacks(retry);
        CookieManager.getInstance().flush();
    }

    @Override
    protected void onResume() {
        super.onResume();
        visible = true;
        bridge.resume();
        if (offline) handler.postDelayed(retry, 1200);
    }

    @Override
    public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (focused && bridge != null) bridge.captureFocusedClipboard();
    }

    @Override
    protected void onDestroy() {
        bridge.close();
        super.onDestroy();
    }

    private int dp(int value) { return Math.round(value * getResources().getDisplayMetrics().density); }
}
