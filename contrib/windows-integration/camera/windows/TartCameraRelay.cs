using System;
using System.IO;
using System.Net;
using System.Net.NetworkInformation;
using System.Net.Security;
using System.Net.Sockets;
using System.Security.Authentication;
using System.Security.Cryptography;
using System.Security.Cryptography.X509Certificates;
using System.Text;
using System.Threading;

internal static class TartCameraRelay
{
    private const int LocalPort = 47837;
    private const int HostPort = 47838;
    private const int FrameBytes = 640 * 480 * 3 / 2;
    private static readonly byte[] Greeting = Encoding.ASCII.GetBytes("TARTCAM1\n");

    private sealed class Settings
    {
        public IPAddress Host;
        public byte[] Pin;
        public byte[] Auth;
        public string Mac;

        public static Settings Load()
        {
            string path = Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "camera.config");
            if (new FileInfo(path).Length > 512) throw new FormatException();
            string[] lines = File.ReadAllLines(path);
            if (lines.Length < 3 || lines.Length > 4) throw new FormatException();
            IPAddress host;
            if (!IPAddress.TryParse(lines[0], out host) || host.AddressFamily != AddressFamily.InterNetwork ||
                !String.Equals(host.ToString(), lines[0], StringComparison.Ordinal)) throw new FormatException();
            byte[] pin = Hex(lines[1], 32);
            Hex(lines[2], 32);
            string mac = lines.Length == 4 ? lines[3].Replace("-", "").Replace(":", "").ToUpperInvariant() : "";
            if (mac.Length != 0) Hex(mac, 6);
            return new Settings {
                Host = host, Pin = pin, Auth = Encoding.ASCII.GetBytes("TARTCAM1 " + lines[2] + "\n"), Mac = mac
            };
        }

        private static byte[] Hex(string value, int bytes)
        {
            if (value.Length != bytes * 2) throw new FormatException();
            byte[] data = new byte[bytes];
            for (int i = 0; i < data.Length; i++) {
                if (!Uri.IsHexDigit(value[2*i]) || !Uri.IsHexDigit(value[2*i+1])) throw new FormatException();
                data[i] = Convert.ToByte(value.Substring(2*i, 2), 16);
            }
            return data;
        }

        public bool CertificateMatches(object sender, X509Certificate certificate, X509Chain chain, SslPolicyErrors errors)
        {
            if (certificate == null) return false;
            using (SHA256 sha = SHA256.Create()) {
                byte[] actual = sha.ComputeHash(certificate.GetRawCertData());
                int difference = 0;
                for (int i = 0; i < Pin.Length; i++) difference |= actual[i] ^ Pin[i];
                return difference == 0;
            }
        }

        public void BindGuestInterface(Socket socket)
        {
            if (Mac.Length == 0) return;
            foreach (NetworkInterface adapter in NetworkInterface.GetAllNetworkInterfaces()) {
                if (adapter.OperationalStatus != OperationalStatus.Up ||
                    !String.Equals(adapter.GetPhysicalAddress().ToString(), Mac, StringComparison.OrdinalIgnoreCase)) continue;
                foreach (UnicastIPAddressInformation ip in adapter.GetIPProperties().UnicastAddresses) {
                    if (ip.Address.AddressFamily != AddressFamily.InterNetwork) continue;
                    socket.Bind(new IPEndPoint(ip.Address, 0));
                    return;
                }
            }
            throw new InvalidOperationException("Configured guest network interface unavailable.");
        }
    }

    private static void Relay(TcpClient viewer, Settings settings)
    {
        viewer.NoDelay = true;
        viewer.SendBufferSize = 1024 * 1024;
        viewer.ReceiveTimeout = 2500;
        viewer.SendTimeout = 4000;
        NetworkStream output = viewer.GetStream();
        // The greeting has a fixed total deadline as well as a per-read timeout.
        DateTime deadline = DateTime.UtcNow.AddMilliseconds(2500);
        foreach (byte expected in Greeting) {
            if (DateTime.UtcNow >= deadline || output.ReadByte() != expected) return;
        }

        using (TcpClient host = new TcpClient(AddressFamily.InterNetwork)) {
            host.NoDelay = true;
            host.ReceiveBufferSize = 2 * 1024 * 1024;
            host.ReceiveTimeout = 12000;
            host.SendTimeout = 4500;
            settings.BindGuestInterface(host.Client);
            Socket localSocket = viewer.Client;
            Socket hostSocket = host.Client;
            // After its greeting the consumer only reads. Readable therefore signals
            // disconnection or a protocol error. Cancel even a stalled TLS handshake.
            using (Timer closed = new Timer(delegate {
                try {
                    if (!localSocket.Poll(0, SelectMode.SelectRead)) return;
                    try { hostSocket.Shutdown(SocketShutdown.Both); } catch (SocketException) { }
                    finally { hostSocket.Close(); }
                } catch (SocketException) { } catch (ObjectDisposedException) { }
            }, null, 0, 150)) {
                IAsyncResult connection = host.BeginConnect(settings.Host, HostPort, null, null);
                using (WaitHandle ready = connection.AsyncWaitHandle) {
                    if (!ready.WaitOne(4000)) return;
                    host.EndConnect(connection);
                }
                using (SslStream stream = new SslStream(host.GetStream(), false, settings.CertificateMatches)) {
                    stream.ReadTimeout = 12000;
                    stream.WriteTimeout = 4500;
                    stream.AuthenticateAsClient(settings.Host.ToString(), null, SslProtocols.Tls12, false);
                    stream.Write(settings.Auth, 0, settings.Auth.Length);
                    stream.Flush();
                    byte[] frame = new byte[FrameBytes];
                    while (true) {
                        int used = 0;
                        while (used < frame.Length) {
                            int read = stream.Read(frame, used, frame.Length - used);
                            if (read == 0) return;
                            used += read;
                        }
                        output.Write(frame, 0, frame.Length);
                    }
                }
            }
        }
    }

    private static int Main()
    {
        Settings settings;
        try { settings = Settings.Load(); }
        catch (Exception) { Console.Error.WriteLine("Camera relay configuration unavailable or invalid."); return 2; }
        TcpListener listener = new TcpListener(IPAddress.Loopback, LocalPort);
        try {
            listener.ExclusiveAddressUse = true;
            listener.Start(1);
            while (true) {
                using (TcpClient viewer = listener.AcceptTcpClient()) {
                    try { Relay(viewer, settings); }
                    catch (IOException) { }
                    catch (SocketException) { }
                    catch (ObjectDisposedException) { }
                    catch (AuthenticationException) { }
                    catch (InvalidOperationException) { }
                }
            }
        } catch (SocketException) {
            Console.Error.WriteLine("Camera relay could not use its local endpoint."); return 3;
        } finally { listener.Stop(); }
    }
}
