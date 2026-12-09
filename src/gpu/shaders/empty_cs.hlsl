// Empty kernel: measures pure dispatch overhead (front-end + thread-group launch + completion).
[numthreads(64, 1, 1)]
void main() {}
