P_drop = [1, 2, 4, 8];
Tout   = [150, 175, 200, 225];

throughput = [
    6751, 6659, 6679, 6647;   % P_drop = 1%
    6671, 6689, 6695, 6699;   % P_drop = 2%
    6646, 6643, 6658, 6644;   % P_drop = 4%
    6641, 6626, 6600, 6630    % P_drop = 8%
];

% ============================================================
% Plot 1: Throughput vs P_drop for different Tout
% ============================================================
figure(1, 'visible', 'off');
set(1, 'position', [0, 0, 800, 500]);

markers = {'o-', 's-', '^-', 'd-'};
hold on;
for t = 1:4
    plot(P_drop, throughput(:, t), markers{t}, 'LineWidth', 1.5, 'MarkerSize', 8);
end
hold off;

xlabel('P_{drop} (%)');
ylabel('Throughput (Bytes/sec)');
title('Throughput vs P_{drop} for Different T_{out}');
legend('T_{out} = 150 ms', 'T_{out} = 175 ms', 'T_{out} = 200 ms', 'T_{out} = 225 ms', ...
       'Location', 'northeast');
grid on;
xlim([0, 9]);
ylim([6500, 6800]);

print('ze_report/figures/throughput_vs_pdrop.png', '-dpng', '-r150');

% ============================================================
% Plot 2: Throughput vs Tout for different P_drop
% ============================================================
figure(2, 'visible', 'off');
set(2, 'position', [0, 0, 800, 500]);

hold on;
for p = 1:4
    plot(Tout, throughput(p, :), markers{p}, 'LineWidth', 1.5, 'MarkerSize', 8);
end
hold off;

xlabel('T_{out} (ms)');
ylabel('Throughput (Bytes/sec)');
title('Throughput vs T_{out} for Different P_{drop}');
legend('P_{drop} = 1%', 'P_{drop} = 2%', 'P_{drop} = 4%', 'P_{drop} = 8%', ...
       'Location', 'northeast');
grid on;
xlim([140, 235]);
ylim([6500, 6800]);

print('ze_report/figures/throughput_vs_tout.png', '-dpng', '-r150');
