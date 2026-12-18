#include <scratch.h>

int add(int a, int b) {
    return a + b;
}

int main(void) {
    int x = 0;
    while (x < 5) {
        move_steps(add(1, 2));
        x += 1;
        wait(0.1);
    }

    if (x == 5) {
        broadcast("done");
    }

    return 0;
}
